# FluidHead

**Beta.** A PTZ camera controller for Windows that moves cameras as smoothly as a human operator: place a start, points on the way and an end on a timeline, shape the motion between them with curves, and run the preset on one or several cameras at once. It speaks VISCA over IP and the HTTP commands of Panasonic cameras, reads the camera's position while moving and measures each camera's real speeds and delay. The user interface is in English and Japanese.

- Download and details: https://apps.fhs.co.jp/fluidhead/en/
- User manual: [English (PDF)](docs/manual/FluidHead-Manual-en.pdf) / [日本語 (PDF)](docs/manual/FluidHead-Manual-ja.pdf)
- Checked on real cameras: FoMaKo FMK20SDI and, in part, Panasonic AW-UE4. Other Panasonic (AW-HE / AW-UE) and Sony (BRC / SRG / ILME-FR7) cameras are supported after the makers' specifications and have not been tried on a real camera. Moving three or more real cameras at once has not been tested yet.

![FluidHead](docs/manual/images/main_en.png)

---

**ベータ版です。** PTZ カメラを、人のカメラマンが操作しているようななめらかな動きで動かす Windows 用のコントローラーです。ダウンロードと説明は https://apps.fhs.co.jp/fluidhead/ にあります。実機で確かめたカメラは FoMaKo FMK20SDI と Panasonic AW-UE4（一部）です。3 台以上の実機を同時に動かす試験はまだ行っていません。

- プリセットに複数のカメラを入れ、1 回の実行で同時に動かします
- カメラごとにスタート・経過点・エンドを置き、点と点のあいだの動き方（加速・減速のカーブ）をタイムラインで調整します
- パン・チルト・ズーム・フォーカス・アイリスを同時に動かせます
- 色温度（または R／B ゲイン）・彩度・色相・明るさ・コントラスト・シャープネスと、露出（ゲイン・シャッター・ゲインリミット・WDR）も、動きに合わせて変えられます
- 校正のときに、カメラが受け付ける機能を調べます。受け付けない機能は、そのカメラでは無効になります
- オートメーションの記録：「● 記録」を押して実行し、動いている間に色・画質や露出を操作すると、次の実行から同じように変わります
- 色温度は、FoMaKo FMK20SDI では R／B ゲインを使って細かく変えるので、段が見えません（3000 K 以上）。他社機では色温度・明るさ・コントラストの番号が違うことがあります
- 手動操作の向き（パン・チルト・ズーム）をカメラごとに反転できます
- 「ホームに戻る」で、カメラ本体のホームポジションへ戻します（FMK20SDI はズームも広角に戻ります）
- タイムラインは下のスクロールバーかホイールで時間方向に動かします。Ctrl＋ホイールで拡大・縮小、目盛りのダブルクリックで全体を表示します
- 「さわって動かす」（F7）：オンの間、タイムラインを押すかなぞると、カメラがその時刻の位置へ動きます
- Shift＋←／→ で、タイムラインの点から点へ移ります。「さわって動かす」がオンなら、カメラも一緒に動きます
- 「プリセット実行モード」（F8）：Enter でスタート位置へ動き、もう一度 Enter で実行します。終わるとカメラはエンドの位置で止まり、表示だけが次のプリセットへ進みます（自動で進めず、自分で選ぶこともできます）
- 「リバース」（F6）：同じ軌道を逆のタイミングで戻ります。色温度やアイリスも、行きと同じ位置で元に戻ります。プリセット実行モードの「リバースネクスト」（Shift+F6）は、戻ったあと次のプリセットへ進みます
- カーブは「すべて」か、パン・チルト・ズームなどの項目ごとに調整できます
- 右上の図に、カメラの今の向きと、スタート・経過点・エンドの構図を枠で表示します。実行中は次に向かう枠が太くなり、通過するとその次へ移ります
- タイムラインは右へいくらでもスクロールでき、点を右端へドラッグすると先へ進みます。黄色い斜線と「限界」は、カメラのいちばん遅い速さでも動き続けられなくなる時間です
- 速さの校正では、各段の速さと、命令してから動き出すまでの時間を測ります。値はプロジェクトのファイルに保存されます
- 種類の違うカメラを 1 つのプリセットに並べても、動き出すまでの時間の差を見込んで命令を送るので、同じ時刻に動きます（校正したカメラ）
- 「全カメラの動きを … にそろえる」：選んだカメラの点の時刻とカーブを、ほかのカメラにも使います。速さが足りないカメラがあれば、全カメラの時間を延ばします
- 元に戻す・やり直し（Ctrl+Z／Ctrl+Y）
- 変更の履歴（Ctrl+H）：変更した項目と、変更前・変更後の値の一覧から、値を 1 つだけ、または、その時点の全体を呼び出せます。履歴はプロジェクトのファイルに保存されます（新しいほうから 300 件）
- FMK20SDI はズームとフォーカスを同時に動かせないので、ズームが止まってからフォーカスを合わせます
- カメラ本体のプリセット呼び出しではなく、アプリが速度コマンドを細かく送り、カメラの位置を読みながら曲線に沿わせます

- 画面は英語と日本語。初めて起動したときに選び（初期値は英語）、あとから「表示」メニューで変えられます
- F11 でフルスクリーンになります

## 対応している通信

| 方式 | 状態 |
|---|---|
| VISCA over IP（Sony 方式 UDP 52381） | 実装済み・FMK20SDI で確認 |
| IP VISCA（TCP、FoMaKo は 5678） | 実装済み・FMK20SDI で確認 |
| VISCA over IP：Sony BRC-X400 系・SRG-X 系・ILME-FR7・BRC-AM7 | 命令表に基づき実装・実機未確認 |
| Panasonic HTTP（AW-UE4、ポート 80） | 実装済み・速さと動きは実機で測定、露出と画質は実機未確認 |
| Panasonic HTTP（AW-HE／AW-UE の首振り機、ポート 80） | 仕様書に基づき実装・実機未確認 |
| シミュレーター（仮想カメラ） | 実装済み |
| PELCO-P/D、NDI | 予定 |

Stream Deck（USB）での操作は、実機で動作を確認済みです。

## ビルド（Windows）

Visual Studio 2022 Build Tools と Qt 6.8（`C:\Qt-oss\6.8.3\msvc2022_64`）を使います。

```
scripts\build.cmd
build\fluidhead_tests.exe          （quick で計算だけ、shot / cal / together で一部だけ）
scripts\build-asan.cmd             （メモリーの誤りを調べる版を build-asan に作る）
build-asan\fluidhead_ui_tests.exe samples\demo-en.fluidhead 2000     （画面を自動で操作する。仮想カメラだけを使う）
build\fluidhead_ui_tests.exe <プロジェクト> images <フォルダー> <en|ja>     （マニュアル用の画面の画像を書き出す）
scripts\build-manual.ps1             （マニュアルの PDF を作り直す）
scripts\package.ps1                  （インストーラーを作る。Inno Setup 6 が必要）
build\FluidHead.exe samples\demo.fluidhead     （英語の名前のサンプルは demo-en.fluidhead）
```

## ライセンス

GNU General Public License v3（LICENSE を参照）。同梱するソフトウェアは THIRD-PARTY-NOTICES.md。質問・不具合の報告は apps@fhs.fukuoka.jp へ（CONTRIBUTING.md）。Copyright (C) 2026 TOSHIYA INOUE
