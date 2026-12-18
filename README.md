# ColorBadge MIMI

![](images/picture1.jpg)

CH32V203K8T6 と SPI の LCD（ST7789 240×240 ほか）で、画像と動画をスライドショーで表示する、小型のカラー表示バッジです。
このリポジトリには、ファームウェア、PC 側の管理ツール（コマンドライン版とブラウザ版）、基板データ（KiCad）が入っています。

A compact, color-display badge that uses a CH32V203K8T6 microcontroller and an SPI-based LCD (such as the ST7789 240×240 display) to show a slideshow of images and videos.
This repository contains the firmware, PC-side management tools (both command-line and browser-based versions), and PCB design files (KiCad).

画像や動画は専用Webアプリから転送できます。Windows, macOS, AndroidのGoogle Chromeから開いてください。

**＞＞＞ [専用Webアプリ](https://verylowfreq.github.io/colorbadge_mimi/) ＜＜＜**

## 構成

```
firmware/               ファームウェアと PC 側ツール
  README.md             仕様、ビルド、使い方の詳細（日本語）
  HARDWARE_V2.md        ピン配置、部品、電池での稼働時間
  AGENTS.md             AI エージェント（と初めて触る人）向けの案内
  build.ninja           手書きのビルド定義
  src/                  ファームウェア本体
  boot/                 CAT Bootloader 2（USB でファームを書き換えるブートローダー、4KB）
  host/                 PC 側ツール（Python。slides.py、catboot.py、capture.py）
  web/                  PC 側ツール（ブラウザ版、WebUSB）
  tools/                画像・フォントの生成、BC1 エンコーダ、実機試験
  ld/, lib/, docs/
  sdk/ch32v20x/         openwch/ch32v20x（submodule）
hardware/               基板（KiCad プロジェクト）
  pcb_mimicolorbadge.kicad_pro / .kicad_sch / .kicad_pcb
```

## はじめかた

```sh
git clone --recurse-submodules https://github.com/verylowfreq/colorbadge_mimi
cd colorbadge_mimi/firmware
ninja
```

ツールチェーン（xPack riscv-none-elf-gcc 15.x、ninja、Python 3）、書き込み方法、使い方は [firmware/README.md](firmware/README.md) を見てください。
ブラウザ版の管理ツールは [firmware/web/](firmware/web/) にあります（firmware/README.md 11.2 節）。

`firmware/` の中の説明やコマンドは、`firmware/` をカレントディレクトリとして書いています。

## 基板

![](images/pcb_front.jpg)

![](images/pcb_back.jpg)


## ライセンス

[MIT License](LICENSE) です（ブートローダー `firmware/boot/` と基板データを含みます）。
ただし、次のものはそれぞれの条件に従います（詳細は [LICENSE](LICENSE)）。

- `firmware/lib/tjpgd/`: TJpgDec（(C)ChaN）。[firmware/lib/tjpgd/LICENSE](firmware/lib/tjpgd/LICENSE)
- `firmware/src/ch32v20x_conf.h`、`ch32v20x_it.c/.h`、`system_ch32v20x.c/.h`、`firmware/ld/ch32v203k8_nzw.ld`: WCH の EVT 由来
- `firmware/sdk/ch32v20x/`: submodule（openwch/ch32v20x）
