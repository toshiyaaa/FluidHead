// Stream Deck access through the Windows HID class driver
// (hid.dll / setupapi.dll). No Elgato software or driver is used.

#include "deck/DeckDevice.h"

#include <QDebug>
#include <QMetaObject>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <windows.h>
#include <setupapi.h>
#include <tlhelp32.h>
extern "C" {
#include <hidsdi.h>
}

namespace fh::deck {
namespace {
constexpr auto kEnumerationInterval = std::chrono::seconds(2);
constexpr DWORD kWriteTimeoutMs = 1000;

QString windowsErrorText(DWORD error) {
  wchar_t *buffer = nullptr;
  const DWORD length = FormatMessageW(
      FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS,
      nullptr, error, 0, reinterpret_cast<wchar_t *>(&buffer), 0, nullptr);
  QString text = length ? QString::fromWCharArray(buffer, int(length)).trimmed() : QString();
  if (buffer) LocalFree(buffer);
  return QStringLiteral("%1 (Windows error %2)").arg(text).arg(error);
}

QList<DeviceInfo> enumerateHidDevices() {
  QList<DeviceInfo> result;
  GUID hidGuid;
  HidD_GetHidGuid(&hidGuid);
  const HDEVINFO set = SetupDiGetClassDevsW(&hidGuid, nullptr, nullptr,
                                            DIGCF_PRESENT | DIGCF_DEVICEINTERFACE);
  if (set == INVALID_HANDLE_VALUE) return result;
  SP_DEVICE_INTERFACE_DATA interfaceData{};
  interfaceData.cbSize = sizeof(interfaceData);
  for (DWORD index = 0; SetupDiEnumDeviceInterfaces(set, nullptr, &hidGuid, index, &interfaceData); ++index) {
    DWORD required = 0;
    SetupDiGetDeviceInterfaceDetailW(set, &interfaceData, nullptr, 0, &required, nullptr);
    if (required < sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W)) continue;
    std::vector<unsigned char> storage(required);
    auto *detail = reinterpret_cast<SP_DEVICE_INTERFACE_DETAIL_DATA_W *>(storage.data());
    detail->cbSize = sizeof(SP_DEVICE_INTERFACE_DETAIL_DATA_W);
    if (!SetupDiGetDeviceInterfaceDetailW(set, &interfaceData, detail, required, nullptr, nullptr))
      continue;
    const QString path = QString::fromWCharArray(detail->DevicePath);
    // Skip other vendors without opening them (keyboards, mice, ...).
    if (!path.contains(QLatin1StringView("vid_0fd9"), Qt::CaseInsensitive)) continue;
    // Zero access opens for attributes even while another app uses the device.
    const HANDLE handle = CreateFileW(detail->DevicePath, 0, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      nullptr, OPEN_EXISTING, 0, nullptr);
    if (handle == INVALID_HANDLE_VALUE) continue;
    HIDD_ATTRIBUTES attributes{};
    attributes.Size = sizeof(attributes);
    const bool ok = HidD_GetAttributes(handle, &attributes);
    CloseHandle(handle);
    if (!ok) continue;
    const auto product = productFor(attributes.VendorID, attributes.ProductID);
    if (!product) continue;
    result.append({path, attributes.VendorID, attributes.ProductID, product->kind,
                   QString::fromLatin1(product->name)});
  }
  SetupDiDestroyDeviceInfoList(set);
  return result;
}

class HidDevice final : public Device {
public:
  explicit HidDevice(const DeviceInfo &info) : Device(info) {
    stopEvent_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
  }
  ~HidDevice() override {
    close(false);
    if (stopEvent_) CloseHandle(stopEvent_);
  }

  void open() override {
    if (started_ || closed_) return;
    started_ = true;
    io_ = std::thread([this] { ioThread(); });
  }

  void setBrightness(int percent) override {
    std::lock_guard lock(mutex_);
    brightness_ = percent;
    wake_.notify_one();
  }
  void setKeyImage(int key, const QByteArray &encoded) override {
    std::lock_guard lock(mutex_);
    keys_[key] = encoded;   // keep only the newest image per key
    wake_.notify_one();
  }
  void setScreenImage(const QByteArray &encoded, const QRect &area) override {
    std::lock_guard lock(mutex_);
    screen_ = encoded;
    screenArea_ = area;
    wake_.notify_one();
  }

  void close(bool resetDisplay) override {
    if (closed_) return;
    closed_ = true;
    {
      std::lock_guard lock(mutex_);
      stopping_ = true;
      resetOnClose_ = resetDisplay;
      keys_.clear();
      screen_.reset();
      wake_.notify_all();
    }
    if (stopEvent_) SetEvent(stopEvent_);
    if (io_.joinable()) io_.join();
    if (writer_.joinable()) writer_.join();
    if (handle_ != INVALID_HANDLE_VALUE) {
      CloseHandle(handle_);
      handle_ = INVALID_HANDLE_VALUE;
    }
  }

private:
  template <typename F> void post(F function) {
    QMetaObject::invokeMethod(this, std::move(function), Qt::QueuedConnection);
  }

  void ioThread() {
    const std::wstring path = info().path.toStdWString();
    handle_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                          FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr, OPEN_EXISTING,
                          FILE_FLAG_OVERLAPPED, nullptr);
    if (handle_ == INVALID_HANDLE_VALUE) {
      const QString detail = windowsErrorText(GetLastError());
      post([this, detail] { emit openFailed(detail); });
      return;
    }
    PHIDP_PREPARSED_DATA preparsed = nullptr;
    HIDP_CAPS caps{};
    const bool capsOk = HidD_GetPreparsedData(handle_, &preparsed) &&
                        HidP_GetCaps(preparsed, &caps) == HIDP_STATUS_SUCCESS;
    if (preparsed) HidD_FreePreparsedData(preparsed);
    if (!capsOk || caps.InputReportByteLength == 0 || caps.OutputReportByteLength == 0) {
      const QString detail = QStringLiteral("HID capabilities unavailable");
      post([this, detail] { emit openFailed(detail); });
      return;
    }
    inputLength_ = caps.InputReportByteLength;
    outputLength_ = caps.OutputReportByteLength;
    featureLength_ = caps.FeatureReportByteLength;
    qInfo().noquote() << QStringLiteral("STREAMDECK opened %1 input=%2 output=%3 feature=%4")
                             .arg(info().productName).arg(inputLength_).arg(outputLength_).arg(featureLength_);
    post([this] { emit opened(); });
    writer_ = std::thread([this] { writerThread(); });
    readLoop();
  }

  void readLoop() {
    std::vector<char> buffer(inputLength_);
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    DWORD error = 0;
    bool stopped = false;
    while (true) {
      ResetEvent(overlapped.hEvent);
      DWORD transferred = 0;
      if (!ReadFile(handle_, buffer.data(), DWORD(buffer.size()), nullptr, &overlapped) &&
          GetLastError() != ERROR_IO_PENDING) {
        error = GetLastError();
        break;
      }
      const HANDLE events[2] = {overlapped.hEvent, stopEvent_};
      const DWORD wait = WaitForMultipleObjects(2, events, FALSE, INFINITE);
      if (wait != WAIT_OBJECT_0) {
        CancelIoEx(handle_, &overlapped);
        GetOverlappedResult(handle_, &overlapped, &transferred, TRUE);
        stopped = true;
        break;
      }
      if (!GetOverlappedResult(handle_, &overlapped, &transferred, FALSE)) {
        error = GetLastError();
        break;
      }
      if (transferred > 0) {
        const QByteArray report(buffer.data(), int(transferred));
        post([this, report] { emit inputReport(report); });
      }
    }
    CloseHandle(overlapped.hEvent);
    if (!stopped) {
      const QString detail = windowsErrorText(error);
      post([this, detail] { emit disconnected(detail); });
      std::lock_guard lock(mutex_);
      failed_ = true;
      wake_.notify_all();
    }
  }

  bool writeReport(const QByteArray &report, OVERLAPPED &overlapped) {
    QByteArray data = report;
    if (data.size() > outputLength_) {
      static std::atomic_bool warned{false};
      if (!warned.exchange(true))
        qWarning().noquote() << "STREAMDECK output report larger than the device report:"
                             << data.size() << ">" << outputLength_;
      return false;
    }
    data.resize(outputLength_, '\0');
    ResetEvent(overlapped.hEvent);
    DWORD written = 0;
    if (!WriteFile(handle_, data.constData(), DWORD(data.size()), nullptr, &overlapped) &&
        GetLastError() != ERROR_IO_PENDING) {
      return false;
    }
    const HANDLE events[2] = {overlapped.hEvent, stopEvent_};
    const DWORD wait = WaitForMultipleObjects(2, events, FALSE, kWriteTimeoutMs);
    if (wait != WAIT_OBJECT_0) {
      // Stopping, or the device stopped accepting reports: cancel and wait
      // for the cancellation so the buffer is no longer in use.
      CancelIoEx(handle_, &overlapped);
      GetOverlappedResult(handle_, &overlapped, &written, TRUE);
      if (wait == WAIT_TIMEOUT) {
        healthy_ = false;
        qWarning().noquote() << "STREAMDECK write timed out";
      }
      return false;
    }
    return GetOverlappedResult(handle_, &overlapped, &written, FALSE) != FALSE;
  }

  bool setFeature(const QByteArray &report) {
    if (featureLength_ == 0) return false;
    QByteArray data = report;
    // Feature reports are sent at the device's length (Mini 17, others 32).
    data.resize(featureLength_, '\0');
    return HidD_SetFeature(handle_, data.data(), ULONG(data.size())) != FALSE;
  }

  void writerThread() {
    const ModelInfo &deck = model();
    OVERLAPPED overlapped{};
    overlapped.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!setFeature(resetFeatureReport(deck)))
      qWarning().noquote() << "STREAMDECK reset failed:" << windowsErrorText(GetLastError());
    (void)writeReport(keyStreamResetReport(deck), overlapped);
    while (true) {
      std::optional<int> brightness;
      std::map<int, QByteArray> keys;
      std::optional<QByteArray> screen;
      QRect screenArea;
      {
        std::unique_lock lock(mutex_);
        wake_.wait(lock, [this] {
          return stopping_ || failed_ || brightness_ || !keys_.empty() || screen_;
        });
        if (stopping_ || failed_) break;
        brightness.swap(brightness_);
        keys.swap(keys_);
        screen.swap(screen_);
        screenArea = screenArea_;
      }
      if (brightness && !setFeature(brightnessFeatureReport(deck, *brightness)))
        qWarning().noquote() << "STREAMDECK brightness failed:" << windowsErrorText(GetLastError());
      for (const auto &[key, image] : keys) {
        for (const auto &report : keyImageReports(deck, key, image)) {
          if (!writeReport(report, overlapped)) break;
        }
        if (stoppingNow()) break;
      }
      if (screen && !stoppingNow()) {
        for (const auto &report : screenImageReports(deck, *screen, screenArea))
          if (!writeReport(report, overlapped)) break;
      }
    }
    bool reset = false;
    {
      std::lock_guard lock(mutex_);
      reset = resetOnClose_ && !failed_ && healthy_;
    }
    // Leave no stale state on the keys after the program exits.
    if (reset && !setFeature(resetFeatureReport(deck)))
      qWarning().noquote() << "STREAMDECK reset at close failed:" << windowsErrorText(GetLastError());
    CloseHandle(overlapped.hEvent);
  }

  bool stoppingNow() {
    std::lock_guard lock(mutex_);
    return stopping_ || failed_;
  }

  HANDLE handle_ = INVALID_HANDLE_VALUE;
  HANDLE stopEvent_ = nullptr;
  std::thread io_;
  std::thread writer_;
  USHORT inputLength_ = 0;
  USHORT outputLength_ = 0;
  USHORT featureLength_ = 0;
  bool started_ = false;
  bool closed_ = false;
  std::atomic_bool healthy_{true};
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stopping_ = false;
  bool failed_ = false;
  bool resetOnClose_ = false;
  std::optional<int> brightness_;
  std::map<int, QByteArray> keys_;
  std::optional<QByteArray> screen_;
  QRect screenArea_;
};

class HidBackend final : public Backend {
public:
  ~HidBackend() override { stop(); }

  void start() override {
    if (thread_.joinable()) return;
    {
      std::lock_guard lock(mutex_);
      stop_ = false;
    }
    thread_ = std::thread([this] {
      while (true) {
        const auto devices = enumerateHidDevices();
        const bool elgato = elgatoSoftwareRunning();
        QMetaObject::invokeMethod(this, [this, devices, elgato] {
          emit devicesEnumerated(devices, elgato);
        }, Qt::QueuedConnection);
        std::unique_lock lock(mutex_);
        if (wake_.wait_for(lock, kEnumerationInterval, [this] { return stop_; })) break;
      }
    });
  }

  void stop() override {
    {
      std::lock_guard lock(mutex_);
      stop_ = true;
      wake_.notify_all();
    }
    if (thread_.joinable()) thread_.join();
  }

  std::unique_ptr<Device> createDevice(const DeviceInfo &info) override {
    return std::make_unique<HidDevice>(info);
  }

private:
  std::thread thread_;
  std::mutex mutex_;
  std::condition_variable wake_;
  bool stop_ = false;
};
} // namespace

bool elgatoSoftwareRunning() {
  const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) return false;
  PROCESSENTRY32W entry{};
  entry.dwSize = sizeof(entry);
  bool found = false;
  for (BOOL ok = Process32FirstW(snapshot, &entry); ok && !found; ok = Process32NextW(snapshot, &entry))
    found = _wcsicmp(entry.szExeFile, L"StreamDeck.exe") == 0;
  CloseHandle(snapshot);
  return found;
}

std::unique_ptr<Backend> createHidBackend() { return std::make_unique<HidBackend>(); }

} // namespace fh::deck
