# Made_in_Heaven v1.0.2 リリースノート

オフラインのシングルプレイ用 32bit（x86）ノベルゲーム向け再生速度調整ツール **Made_in_Heaven v1.0.2** の初回公開リリースです。

---

## 主な機能
- **`Alt + O` ゲーム内オーバーレイ（Dear ImGui / DX9）**
  - ゲーム画面上に半透明メニューを表示し、プリセット（`1.0x` / `1.25x` / `1.5x` / `1.75x` / `2.0x` / `2.5x`）やスライダーでリアルタイムに速度を変更できます。
  - 表示中は ImGui 自前のソフトウェアカーソルを描画し、クライアント領域内の OS カーソルを非表示にすることで、ムービー再生中のカーソル点滅や二重表示を防ぎます。
  - コントローラー画面（`Made_in_Heaven.exe`）と双方向同期します。
- **自動アタッチ**
  - 既定 ON（対象: `Game.exe`）。ゲーム起動を検知して自動で接続し、終了後は再び待機状態に戻ります。
- **音程維持のボイス倍速（SoundTouch + XAudio2_7）**
  - `0.50x` 〜 `3.00x` の範囲で音程を維持したまま再生速度を調整できます（`1.00x` 時はバイパス）。
  - 既定の「モノラルのみ (ボイス優先)」で BGM を等倍に保ったままボイスのみ高速化します。
- **ゲーム進行・字幕テンポ連動（タイマー + D3D9 FPS 連動）**
  - 進行タイマーと Direct3D 9 のフレーム制御（`SKIP` / `IMM`、最大 240fps）を連携し、立ち絵や字幕もテンポよく進めます。
  - セーブ時刻に影響する壁時計 API や `Sleep` / `SleepEx` は改変しないため、セーブ日時や Windows キー切り替えを妨げません。
- **動画再生・デコード系 DLL の自動等倍除外**
  - OP / ED ムービー再生中の映像・音声の同期ズレを防ぐため、DirectShow / Media Foundation 等の主要動画系 DLL からのタイマー呼び出しを自動的に等倍（実時刻）で通します。
- **入力貫通ガード（オーバーレイ表示中のみ）**
  - オーバーレイ操作中のクリックやキー入力が裏のゲームに伝わらないよう遮断します（非表示時は 100% 素通し）。

---

## 動作確認済み環境・タイトル
- Windows 10 / 11（64bit OS 上の 32bit プロセス）
- 無印『STEINS;GATE』
- 『STEINS;GATE 0』

---

## 配布パッケージ内容（`Made_in_Heaven-v1.0.2-win32.zip` / 6 ファイル）
- `Made_in_Heaven.exe`（コントローラー GUI / 32bit x86）
- `Made_in_Heaven-hook.dll`（フック DLL / 32bit x86）
- `README.md`
- `LICENSE`（MIT License）
- `THIRD_PARTY_NOTICES.md`
- `COPYING.TXT`（SoundTouch の LGPL-2.1 全文）

---

## ご注意
- アンチチート搭載ゲームやオンラインゲームでは絶対に使用しないでください。
- 本ツールの自作コードは MIT License です。`Made_in_Heaven-hook.dll` には LGPL-2.1 の SoundTouch が静的リンクされているため、完全なソースコードを GitHub（https://github.com/Dreadnought-1906/Made_in_Heaven ）で公開しています。詳細は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) および `COPYING.TXT` をご確認ください。
