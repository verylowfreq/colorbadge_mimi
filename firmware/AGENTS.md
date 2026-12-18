# AGENTS.md — AI エージェント向けガイド

このリポジトリで作業する AI エージェント（と、初めて触る人）向けの案内です。
全体の地図、作業の手順、壊しやすい約束事をまとめます。詳しい仕様の正本は `README.md` で、ここからは章番号で参照します。

## 1. 何を作っているか

CH32V203K8T6（RISC-V、64KB コード / 20KB RAM、96MHz）で動く、小型のカラー表示バッジのファームウェアと、PC 側の管理ツールです。

- **表示:** 本命は ST7789（240×240、SPI）です。画面はパネルに対して右に 90° 回転させています。
  - 320×240 の LCD（ST7789 系の 240×320 パネルを横向きで、または ILI9341）にも対応しています（`LCD_CONTROLLER`、`LCD_W`、README 7.4 節）。`build.ninja` の既定は ST7789（240×240）です。`defines` を空にし、`image_size` を 320×240 にすると、試験用の ILI9341 になります。
  - 画像の大きさは LCD の大きさと同じです。PC 側のツールは、デバイスが返す大きさ（GET_INFO）に合わせて変換します。
- **保存:** 外付け SPI Flash（AT25SF321B、4MB、32KB × 128 スロット）に、BC1（DXT1）で圧縮した静止画と動画を、どのスロットからでも続けて置きます（合わせて最大 20 個。プロトコル版 5）。動画ごとに再生回数を決められます。
- **書き込み:** PC から USB（Vendor class + WinUSB）で行います。コマンドライン版の `host/slides.py` と、ブラウザ版（WebUSB）の `web/index.html` があります。
- **ライブ表示:** USB でつないでいる間は、PC から送ったフレームを Flash に書かずに表示できます（LIVE_FRAME）。スイッチの状態も読めます（GET_INPUT）。ライブ表示中、スイッチは本体では何もしません（README 9.5 節）。
- **ブートローダー:** 内蔵 Flash の先頭 4KB に、自作の CAT Bootloader 2（`boot/`）を置きます。ファーム自体も USB で書き換えられます（`host/catboot.py`。README 17章）。アプリは 0x08001000 から始まります。
- **電源:** 普段は USB なしで、NiMH 1 本から 3.3V に昇圧して動きます。そのため省電力が重要です。
- **ハードウェアの版:** 今は V2 です（`HARDWARE_V2.md`）。README の「V1」は以前の基板のことです。

## 2. 最初に読むもの

| 知りたいこと | 読む場所 |
|---|---|
| ピン配置、部品、Flash の代替品、電池での稼働時間 | `HARDWARE_V2.md` |
| ビルド、書き込み、使い方 | `README.md` 1章、12章、14章 |
| メモリマップ（内蔵 Flash、RAM、外付け Flash のスロット） | `README.md` 3章 |
| ソフトウェアの層と、ファイルごとの役割 | `README.md` 5章（5.2 がファイル一覧） |
| USB プロトコル（版 5）と書き込みの流れ | `README.md` 9章、`src/usb/proto.h` |
| メインループ、省電力、表示の状態 | `README.md` 10章 |
| 設定マクロの一覧 | `README.md` 13章、`src/config.h` |
| 実測値（描画時間、消費電流） | `README.md` 15章 |
| 過去にハマったこと | `README.md` 16章 |
| JPEG と BC1 の比較（BC1 を採用した理由） | `docs/codec-bench.md` |
| ブートローダー（入り方、プロトコル 2、保護、実機での確認） | `README.md` 17章、`boot/catboot_proto.h` |

## 3. ディレクトリ構成

```
src/                ファームウェア本体（WCH SDK を使う側）
  main.c            初期化の順序とメインループ
  app.c             USB コマンドの実行、書き込みの進行、スライドショー、動画の再生、ライブ表示
  menu.c            設定メニュー（SW1 の長押し。項目の表 items[]、画面の割り付け、操作）
  font.c            フォントの検索と、四角と文字列を帯に描いて LCD に送る描画
  version.c/.h      製品名、ファームの版（FW_VERSION）、ビルドの日付
  slots.c           外付け Flash のスロット管理（ヘッダ、消去、CRC で照合してコミット）
  extflash.c        AT25SF321B のドライバ（ディープパワーダウンからの自動復帰を含む）
  st7789.c          LCD ドライバ（ST7789 と ILI9341。違うのは初期化だけ。上下反転も）
  spibus.c          SPI1 を LCD と Flash で共有するための切り替えと DMA
  power.c           Sleep（WFI + TIM3）、Flash の DPD、使わないピン、計測用の信号 PD0/PD1
  battery.c         電池（NiMH）の電圧（PA4 を ADC1 の CH4 で読み、設定メニューに表示）と USB 給電の検出（PA10）
  backlight.c       PA3 = TIM2_CH4 の PWM（SW1 の短押しで 4 段階）
  buttons.c         スイッチ（PA0〜PA2）、チャタリング除去、SW2+SW3 の同時押し、SW1 の長押しの判定
  timebase.c        SysTick による時間（唯一の時間の基準）
  clockguard.c      WCH-LinkE が書き換えた PLL の設定を直す
  bootreq.c         ブートローダーへの切り替え（BKP にマークを書いてリセット）
  codec/bc1.c       BC1 → RGB565 BE のデコーダ
  config.h          ピンと設定マクロ（多くは #ifndef で、build.ninja の defines から上書きできる）
  usb/              USB スタック（WCH SDK を使わない。独自のレジスタ定義）
    proto.h         プロトコルとスロット形式の定義（ファームとホストで共通）
    usbapp.c        プロトコル処理。割り込み側とメインループ側の橋渡し
    usbd.c, desc.c  USBD コアとディスクリプタ（チュートリアルから移植）
  bench/            コーデックの計測用ファーム（ninja bench）
boot/               CAT Bootloader 2（4KB。SDK も割り込みも使わない。ポーリング型の USB）
  main.c            起動の判定、アプリへのジャンプ、Flash の操作、プロトコル
  usb.c             USBD とディスクリプタ（src/usb の usbd_hw.h などのヘッダだけを使う）
  catboot_proto.h   メモリマップ、マーク、プロトコル（ブートローダー、アプリ、ホストで共通）
  startup.S, catboot.ld
host/slides.py      PC 側ツール（コマンドライン、pyusb）
host/catboot.py     ブートローダーを使って内蔵 Flash を書き換える
host/capture.py     デスクトップの四角い範囲をライブ表示で送り続ける（slides.py を使う）
web/                PC 側ツール（ブラウザ、WebUSB）
  index.html        UI
  slides-core.js    DOM に依存しないロジック（プロトコル、CRC、RGB565、BC1）。Node でも動く
  test-core.js      slides-core.js の Node テスト
  test-ui.html      UI の自動テスト（ブラウザで開く）
tools/              gen_image.py（テストパターン、RGB565 変換）、bc1.py（BC1 のエンコーダ）、gen_bench.py、
                    gen_font.py（設定メニューのフォント。ビルドのときに build/gen/menu_font.c を作る）、
                    hwtest.py（実機での回帰試験）
ld/                 リンカスクリプト（コード 60KB（0x1000 から）+ 非 ZeroWait 領域の内蔵画像）
lib/tjpgd/          JPEG デコーダ（ベンチマーク用のみ）
sdk/ch32v20x/       openwch/ch32v20x の submodule（b375bbb 固定。編集しない）
build.ninja         手書きのビルド定義
```

## 4. ビルドとテスト

```sh
git submodule update --init       # 初回のみ（SDK）
ninja                             # build/firmware.bin（コード）、build/image.bin（内蔵画像）、build/boot/catboot.bin
                                  # （設定メニューのフォント build/gen/menu_font.c も作る）
node web/test-core.js             # ブラウザ版のロジックのテスト
```

- **ツールチェーン:** xPack `riscv-none-elf-gcc` 15.x、ninja、Python 3（pillow numpy pyusb libusb-package）。動画の変換には ffmpeg も要ります。
- **フォント:** 設定メニューのフォントは、`build.ninja` の `menu_font`（既定は Windows 付属の BIZ UDゴシック Bold、OFL）から作ります。ほかの PC では、パスを書き換えます。
- **新しい .c ファイルを足したとき:** `build.ninja` に、オブジェクトのビルド行と、`firmware.elf` のリンク一覧の両方を追加します。`version.o` の暗黙の依存の一覧（ビルドの日付を新しく保つため）にも足します。USB 側（`src/usb/`）のファイルには `incs = $usb_incs` を付けます。
- **設定を変えて試すとき:** `build.ninja` の `defines =` を一時的に書き換えます（例: `-DIDLE_SLEEP=0`）。試したあとは元（`-DLCD_CONTROLLER=LCD_ST7789`）に戻してからコミットします。
- **ブートローダーの大きさ:** `boot/catboot.ld` が 4KB を上限にしています（いまは 3,960B、残り 136B）。超えるとリンクが失敗します。`-msave-restore` と `-fno-jump-tables` で縮めています。`-Oz` と `-flto` は効きません。CH32V203 は Zcb / Zcmp を持たないので、使えません。
- **サイズの確認:** リンク時の `RAM 100%` は、スタックを RAM の末尾に置いているための見かけの値です。実際の使用量は `.data + .bss` で約 13.7KB（LCD の幅が 320 なら約 14.9KB）と多いので、大きな静的バッファを足すときは注意します。
- **ホスト側の変換の一致:** RGB565 変換と BC1 のエンコードは、Python 版と JS 版でビット単位で一致させています。比べ方は README の 11.2 節にあります。

## 5. 一緒に直す必要がある場所

1 か所だけ変えると食い違うものです。

| 変えるもの | 一緒に直すもの |
|---|---|
| USB プロトコル、スロット形式（`src/usb/proto.h`） | `host/slides.py` の struct 定義、`web/slides-core.js` の解析、`web/test-core.js`、README 8章・9章。互換性がなくなるなら `SLD_PROTO_VERSION` を上げる |
| BC1 の形式 | `src/codec/bc1.c`、`tools/bc1.py`、`web/slides-core.js`（エンコードは Python 版と JS 版でビット単位で一致させる） |
| RGB565 の変換 | `tools/gen_image.py` と `web/slides-core.js` |
| ピン配置 | `HARDWARE_V2.md`、`src/config.h`（先頭のコメントの配線表も）、`src/power.c` の使わないピンの一覧、README 2章 |
| 設定マクロ | README 13章の表 |
| LCD の大きさ（`LCD_W` / `LCD_H`、`LCD_CONTROLLER`） | `build.ninja` の `image_size`（内蔵画像の大きさ）。`image.bin` も書き込み直す |
| ブートローダーのプロトコル、マーク、メモリマップ（`boot/catboot_proto.h`） | `boot/main.c`、`boot/usb.c`、`host/catboot.py` の struct 定義、catupload（別のリポジトリ、`catboot2` ブランチ）、`src/bootreq.c`、README 17章 |
| アプリの先頭番地（0x08001000） | `ld/ch32v203k8_nzw.ld`、`boot/catboot_proto.h`（`CATBOOT_APP_START`）、`boot/catboot.ld`（4KB）、wlink のアドレス（README 1章、14.1 節、build.ninja のコメント） |
| アプリのベンダリクエスト 0x16（ブートローダーへの切り替え） | `src/usb/usbapp.c`、`src/app.c`、`host/slides.py`、`host/catboot.py`、`web/slides-core.js`、`web/test-core.js` |
| 設定メニューの項目、文字列（`src/menu.c`） | フォントは `ninja` で自動で作り直される（ほかに直すところはない）。README 10.2 節 |
| LCD の向き（`LCD_MADCTL`、オフセット） | 上下反転のときの値 `LCD_MADCTL_FLIP` / `LCD_X_OFFSET_FLIP` / `LCD_Y_OFFSET_FLIP`（`src/config.h`） |
| ファームの版 | `src/version.h` の `FW_VERSION` |
| 動作や数値の変更 | README の該当する章。実測値は日付と条件を添えて 15章へ |

## 6. 壊しやすい約束事

ファームウェアを変えるときは、次のことを守ってください。理由は README の該当する章にあります。

- **main はユーザーモードで動く（4.2 節）:**
  - `mstatus` に触れると不正命令例外になります。
  - 割り込みの禁止と許可には、WCH 独自の CSR である GINTENR（0x800）を使います（`irq_save()`）。
  - HPE は `main()` の先頭で無効にしています。割り込みハンドラには、標準の `__attribute__((interrupt))` を使います。
- **時間（4.3 節）:** SDK の `Delay_Ms` / `Delay_Us` は使用禁止です（SysTick を止めてしまうため）。`timebase.h` の `delay_ms`、`millis()`、`tb_ticks()` を使います。
- **USB 割り込み（5.1 節）:** SPI、Flash、LCD には一切触れません。割り込みではコマンドを受け付け、データをバッファに入れるだけです。消去、書き込み、描画はメインループで行います。
- **SPI1 の共有（6章）:**
  - Flash と LCD に触る前に、必ず `spibus_select()` を呼びます。
  - LCD への画素の書き込みが Flash の読み出しで中断されたときは、RAMWRC（0x3C）で続きから再開します（`st7789.c`）。まだ 1 画素も書いていなければ、RAMWRC ではなくウィンドウを開き直します（反転時に画像がずれた。README 16章）。
  - spibus はメインループからだけ使います。
- **USB スタックと SDK の分離（5.3 節）:** `src/usb/*.c` から SDK のヘッダを include しないでください（マクロ名が衝突します）。SDK 側から見てよいのは、`usbapp.h`、`proto.h`、`timebase.h` だけです。
- **printf:** V2 では PA9 が LCD DC なので、UART のログは出ません（`debug.o` は `-DDEBUG=0`）。状態は `slides.py status` と USB のデバッグログ（`g_log`）で調べます。
- **Sleep（10.0 節）:**
  - WFI で眠るのは、USB のバスが止まっている間（ホストがいない間）だけです。
  - ホストがつながっている間に眠ると、USB が認識されなくなります。これは実機で再現を確かめています。
- **外付け Flash のディープパワーダウン:** Flash に新しいコマンドを足すときは、`extflash.c` の `begin()` を通してください。DPD からの復帰（ABh）は、そこから呼ぶ `wake()` で行っています。
- **書き込みの順番:** スロットのヘッダは最後に書きます（`slots_commit`）。途中で電源が切れても、壊れた画像は表示されません。
- **DMA:** DMA で送るダミーのデータは SRAM に置きます（`const` だと Flash に置かれることがあります）。
- **クロック:** SYSCLK は 96MHz（HSI）に固定しています。USB には 48MHz が必要で、非 ZeroWait 領域の読み出しには制限があるためです（3.1 節、4.1 節）。
- **リンカ:** `.nzw_image` は `KEEP` しないと `--gc-sections` で消えます。
- **ブートローダー（README 17章）:**
  - アプリは 0x08001000（CPU の番地では 0x1000）から始まります。`firmware.bin` を 0x08000000 に書くと、ブートローダーが消えます。
  - ブートローダーは、0x08000000〜0x08000FFF の消去と書き込みを断ります。この保護を弱める変更（許可リストを広げる、FLASH_CTLR の bit 29 やオプションバイトに触る）はしないでください。
  - ブートローダーは、ホストが来るまで待ち続けます（時間切れでアプリに戻る処理は入れない。ユーザーの指示）。
  - BKP_DATAR10 は、ブートローダーのマーク専用です。アプリでほかの用途に使わないでください。
  - ブートローダーは 4KB に収める必要があります。機能を足すときは、`ninja` の memory usage を見てください。

## 7. 実機での作業

- **書き込み（14.1 節）:**

  ```sh
  wlink flash -a 0x08000000 build/boot/catboot.bin   # ブートローダー（最初の 1 回と、変えたとき）
  wlink flash -a 0x08001000 build/firmware.bin
  wlink flash -a 0x08010000 build/image.bin          # 内蔵画像を変えたときだけ
  ```

  - ブートローダーが入っていれば、WCH-LinkE なしでも書けます: `python host/catboot.py flash build/firmware.bin`（動いているアプリを自動でブートローダーに切り替えます）。

  - wlink は 0.1.2 以降が必要です。0.1.1 は接続できません。
- **wchisp に ELF / HEX を渡してはいけません:** ブートローダー領域まで消えます（16章）。
- **WCH-LinkE の 3.3V:**
  - 3.3V のピンを基板につないでいないと、wlink は接続できません（`protocol error: 0x55`）。
  - つないでいる間は、LinkE が基板に給電します。
  - 消費電流を測るときは「書き込む → 3.3V を外す → 測る」の順にします。
- **回帰試験:** ファームや USB まわりを変えたら、書き込んだあとに `python tools/hwtest.py` を実行します（README 14.3 節）。試験を足したときは、README の表も直します。
- **USB デバイスを開けるのは 1 つのアプリだけ:** ブラウザ版を開いたままだと、`slides.py` は Access denied になります。
- **人の手が要る作業:** USB の抜き差し、配線、リセットボタン、電源のつなぎ替えなどです。必要になったら、何をしてほしいかを具体的に頼んでください。
- **消費電流の測定:** Nordic PPK2 を使います。手順と過去の結果は README 15.1 節にあります。PPK2 の電圧の設定は、ユーザーの指示なしに変えないでください。

## 8. リポジトリの約束事

- **言語:**
  - ユーザーとのやりとり（質問、報告、方針の説明）は日本語で行います。
  - ドキュメント（README.md、HARDWARE_V2.md、docs/、このファイル）は日本語です。短い文で、です・ます調で書きます。
  - コードのコメントとコミットメッセージは英語です。
- **コミットメッセージ:** 英語で、1 行の要約のあとに、箇条書きで変更点と理由を書きます（`git log` を参照）。
- **改行コード:**
  - ほとんどのファイルは LF です。
  - `HARDWARE_V2.md`、`tools/gen_image.py`、`web/test-ui.html` は CRLF です。
  - 編集するときは、元の改行コードを保ってください（`core.autocrlf` は false です）。改行コードがまるごと変わると、差分が全行になります。
- **コミットしないもの:**
  - ルートにある `*.pdf`（データシート）、`*.mp4`（試験用の動画）、`powerlog/`（計測ログ）。
  - `build/` と、ルートに置いた画像は `.gitignore` 済みです。
- **コミットとプッシュ:** ユーザーに頼まれたときだけ行います。
- **新しい構造の変更:** 大きな変更は、先に方針を説明して合意を取ってから実装すると、やり直しが少なくて済みます。
