# Made_in_Heaven（天堂制造）

A personal 32-bit (x86) Windows utility for offline single-player visual novels that adjusts voice playback speed (pitch-preserving via SoundTouch), game timer speed, and Direct3D 9 frame pacing in real time, complete with an `Alt+O` in-game overlay and auto-attach support.

> **オフラインのシングルプレイ用ノベルゲーム（32bit Windows / XAudio2_7 + Direct3D 9）向け** の再生速度・読書テンポ調整ツールです。  
> オンラインゲームやアンチチート搭載ゲームでの使用は厳禁です。

---

## 動作確認済みタイトル
- 無印『STEINS;GATE』（32bit Windows 版）
- 『STEINS;GATE 0』（32bit Windows 版）

※ 両タイトルで、音程維持のボイス倍速・BGM 分離・立ち絵・字幕（FPS 連動）・`Alt+O` ゲーム内オーバーレイ・自動アタッチ・入力貫通ガード・Windows キー切り替えの正常動作を確認しています。

---

## 主な機能
1. **`Alt + O` ゲーム内オーバーレイ（Dear ImGui / DX9）**
   - ゲーム画面の最前面に半透明メニューを表示（長押しリピート無視、Windows 警告音・メニュー誤起動抑制）。
   - オーバーレイ表示中は ImGui 自前のソフトウェアカーソル（`io.MouseDrawCursor = true`）を描画し、クライアント領域内の OS カーソルを隠すことでムービー再生中のカーソル点滅や二重表示を防止（非表示時はゲーム側へ復元）。
   - ボイス倍率スライダー＋プリセット（`1.0x` / `1.25x` / `1.5x` / `1.75x` / `2.0x` / `2.5x`）、各種 ON/OFF、進行倍率の連動／独立設定、音声フィルタ切替、FPS / モード表示、`Reset 1.00x`、`Close (Alt+O)`。
   - コントローラー GUI（`Made_in_Heaven.exe`）と共有メモリ経由で双方向同期。
2. **自動アタッチ**
   - 既定で ON（対象: `Game.exe`）。約 1 秒間隔で起動を検知して自動注入。
   - `.exe` 名の完全一致、または exe 名／ウィンドウタイトルの部分一致（カンマ／空白区切りで複数指定可）。
   - 対象終了を検知すると自動切断し、次回起動時も自動で再接続。手動「更新」「アタッチ」「起動してアタッチ...」も併用可能。
3. **音程維持のボイス倍速（SoundTouch + XAudio2_7）**
   - `0.50x` 〜 `3.00x` を細かく調整（`1.00x` 時は完全バイパス）。
   - 既定の「モノラルのみ (ボイス優先)」で **BGM（2ch）を等倍のまま維持** し、ボイス（1ch）のみ倍速化。
4. **ゲーム進行・字幕テンポ連動（タイマー + D3D9 FPS 連動）**
   - `QueryPerformanceCounter` / `GetTickCount` / `GetTickCount64` / `timeGetTime` を単調増加のままスケール（壁時計 `GetSystemTimeAsFileTime` は非改変のためセーブ日時を壊しません）。
   - `Sleep` / `SleepEx` は未フックのまま維持し、OS の応答性や Windows キー切り替えを保護。
   - DirectShow / Media Foundation / デコーダー等の主要動画再生系 DLL からのタイマー呼び出しは自動的に実時刻（等倍）へパススルーし、OP/ED ムービー再生時の映像・音声同期ズレを軽減（`LdrRegisterDllNotification` で動的ロード直後から即座に除外）。
   - 途中アタッチ時は **`SKIP` モード**（ブレゼンハム Present 間引き）、起動時アタッチやデバイスリセット後は **`IMM` モード**（`D3DPRESENT_INTERVAL_IMMEDIATE` + ペース制御）で最大 240fps まで加速。
   - D3D9 / DirectInput 8 の RVA はコントローラー側で事前解決するため、**ゲームプロセス内でのダミーウィンドウ／ダミーデバイス生成はゼロ** です。
5. **入力貫通ガード（オーバーレイ表示中のみ）**
   - User32 ポーリング（`GetAsyncKeyState` / `GetKeyState` / `GetKeyboardState`）、`PeekMessage` / `GetMessage`、`GetRawInputData`、DirectInput 8（`GetDeviceState` / `GetDeviceData`）をオーバーレイ表示中・外部呼び出し元のみ遮断。
   - 非表示時は **100% 素通し**。閉じるボタン押下直後の誤操作防止（150ms 猶予）付き。

---

## 使い方（クイックスタート）
1. `Made_in_Heaven.exe` と `Made_in_Heaven-hook.dll` を同じフォルダに置きます。
2. `Made_in_Heaven.exe` を起動します（既定で「自動アタッチ」ON / 対象 `Game.exe`）。
3. ゲームを起動すると自動でアタッチされます（必要に応じて手動で「更新 → アタッチ」または「起動してアタッチ...」）。
4. ゲーム画面で **`Alt + O`** を押してオーバーレイを開き、プリセットボタンやスライダーで速度を調整します。

---

## ホットキー一覧
| キー | 動作 |
| :--- | :--- |
| `Alt + O` | ゲーム内オーバーレイの開閉 |
| `Ctrl + Shift + ]` | ボイス速度 `+0.05x` |
| `Ctrl + Shift + [` | ボイス速度 `-0.05x` |
| `Ctrl + Shift + 0` | ボイス速度 `1.00x` リセット |

---

## 既定値
| 項目 | 初期値 |
| :--- | :--- |
| ボイス再生速度 | `1.00x`（範囲: `0.50x` 〜 `3.00x`） |
| 対象モード | モノラルのみ (ボイス優先) |
| 音程維持 (SoundTouch) | ON |
| ゲーム進行を倍速にする | ON（ボイス倍率に連動） |
| VSync解除 / FPS連動 (最大240fps) | ON |
| 自動アタッチ | ON（対象: `Game.exe`） |

※ 初期倍率は `1.00x` のため、アタッチ直後に勝手に加速することはありません。倍率を上げた瞬間からボイス・進行・字幕が連動して速くなります。

---

## ビルド手順（32bit / x86）
### 必要な環境
- Windows 10 / 11
- Visual Studio 2022（または Build Tools for Visual Studio 2022 — **C++ によるデスクトップ開発**）
- CMake 3.20 以上
- Ninja（Visual Studio 2022 同梱のものを自動検出します）

### ビルドコマンド
リポジトリルートで PowerShell を開き、以下を実行します：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1
```

既定では `build-v1.0.2\bin\` に以下のバイナリが出力されます：
- `Made_in_Heaven.exe`（コントローラー GUI / x86）
- `Made_in_Heaven-hook.dll`（フック DLL / x86）
- `xaudio2_7_test.exe`（音声・タイマー・動画系 DLL 除外自動テスト）
- `d3d9_vsync_test.exe`（D3D9・オーバーレイ・入力ガード自動テスト）

### 自動テスト実行
```powershell
.\build-v1.0.2\bin\xaudio2_7_test.exe
.\build-v1.0.2\bin\d3d9_vsync_test.exe
```

---

## ライセンス / License
- 本ツールの自作コード部分: **MIT License**（[LICENSE](LICENSE) を参照）
- サードパーティライブラリ: 詳細は [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md) を参照してください。
  - **MinHook**（HDE32 / HDE64 含む）: BSD 2-Clause License
  - **Dear ImGui**: MIT License
  - **SoundTouch Audio Processing Library**: **GNU Lesser General Public License v2.1 (`LGPL-2.1`)**
    - 全文: ソースリポジトリの `third_party/soundtouch/COPYING.TXT`、配布 zip ルートの `COPYING.TXT`
    - 現在の構成では SoundTouch を `Made_in_Heaven-hook.dll` に静的リンクしているため、LGPL-2.1 に従いソースコード全体を GitHub リポジトリで公開しています（https://github.com/Dreadnought-1906/Made_in_Heaven ）。

---

## 注意事項・免責
- **アンチチート搭載ゲームやオンライン／マルチプレイゲームでは絶対に使用しないでください**（DLL インジェクション・API フックを行うため、アカウント停止等のリスクがあります）。
- タイトルによっては本体 `.exe` が直接動画再生クロックを制御しているため、OP/ED ムービー再生中に映像と音声がズレる場合があります。その際は **`Alt + O`** でゲーム内オーバーレイを開き、一時的に `Reset 1.00x`（または `Game Speed` OFF）で回避してください（『STEINS;GATE』では `Ctrl` がメッセージスキップキーのため、`Ctrl+Shift+0` ではなく `Alt + O` の使用を推奨します）。
- オフラインのシングルプレイ作品における個人的な読書テンポ調整用途を想定しています。
- 使用前にゲームのセーブデータをバックアップすることを推奨します。
- 本ソフトウェアは無保証で提供されます。使用により発生したいかなる損害についても作者は責任を負いません。
