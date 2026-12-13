#pragma once
// Setup of the Stream Decks: on / off, brightness, and what every key and dial does. Changes work at once.
#include "deck/DeckController.h"

#include <QDialog>

#include <functional>

class QCheckBox;
class QComboBox;
class QLabel;
class QPushButton;
class QSlider;
class QVBoxLayout;

namespace fh {

class DeckDialog : public QDialog {
    Q_OBJECT
public:
    explicit DeckDialog(deck::Controller *controller, QWidget *parent = nullptr);

private:
    deck::ModelKind kind() const;
    void change(const std::function<void(deck::Layout &)> &f);
    void apply();
    void rebuild();        // another model
    void refresh();
    void chooseAction(int key);

    deck::Controller *m_controller;
    deck::Settings m_settings;
    QCheckBox *m_on = nullptr;
    QLabel *m_status = nullptr;
    QSlider *m_brightness = nullptr;
    QComboBox *m_model = nullptr;
    QLabel *m_pageText = nullptr;
    QPushButton *m_addPage = nullptr;
    QPushButton *m_removePage = nullptr;
    QVBoxLayout *m_keysPlace = nullptr;
    QWidget *m_keysBox = nullptr;
    QList<QPushButton *> m_keys;
    int m_page = 0;
};

} // namespace fh
