# Akatsuki / Epinephrine アーキテクチャ & ソース構成

対象：Windows 11 ARM64 上で動作する 100% オープンソースの WDDM 2.2 ディスプレイ／Qualcomm Adreno GPU ドライバ（**Epinephrine**）。

---

## 1. 全体スタック構成

```text
Windows 11 アプリ / DWM / Edge / WinUI 3 / D3D11
  │
  ▼  (Direct3D 11 / DXGI)
epiumd.dll          WDDM 2.0 UMD ルーター（src/epinephrine/umd/）
  ├─ 通常経路 ──► epiumd_vk.dll        D3D11 → dxbc-spirv → Vulkan 1.3（src/epinephrine/umd_vk/）
  │                   │                  （ゼロコピー VkImportEpinephrineGpuVaInfoEPI）
  │                   ▼
  │               vulkan_freedreno.dll Mesa Turnip Vulkan 1.3（SPIR-V → NIR → ir3 → PM4）
  │                                      WDDM バックエンド：src/turnip/tu_knl_epinephrine.cc
  └─ 非常退避 ──► d3d10warp.dll        WARP 自動フォールバック（epiumd_warp.inc）
                      │
                      ▼  (D3DKMT* / WDDM 2.2 DDI)
Epinephrine.sys     WDDM 2.2 KMD（src/epinephrine/）
  ├─ VidPn / パネル / VSync / 輝度     bdd*.cxx, epi_dsi.cxx, epi_vsync.cxx, epi_panel.cxx
  ├─ VidMm / ページング / フェンス     epi_wddm.cxx, wddm/*.inc
  ├─ W-4b 非同期ゼロコピー MDP Flip    epi_w4b.inc, wddm/scanout_worker.inc
  ├─ W-5 保護モード PM4 実行           epi_w5*.inc, runtime/session.inc
  └─ Adreno 642L GMU / SMMU / ZAP      epi_gmu.cxx, gmu/*.inc, epi_smmu.cxx, epi_zap.cxx
                      │
                      ▼  (ハードウェア)
SM7325 / Qualcomm Adreno 642L + MDP VIG0 + コマンドモード OLED パネル
```

- **ネイティブ Vulkan / DXVK / `vkd3d-proton` 経路**：`vulkan-1.dll` → `vulkan_freedreno.dll`（`tu_knl_epinephrine.cc` + Win32 WSI）→ `Epinephrine.sys` へ直接接続（`epiumd_vk.dll` を介さない）。

---

## 2. 主要な設計ポイント

1. **WDDM 2.2 報告**：`SetVidPnSourceAddressWithMultiPlaneOverlay3` を未実装のまま WDDM 2.3 を名乗ると DWM 再起動時の `DisableMPOPlanes` で NULL 呼び出し（BugCheck `0x3B`）が起きるため、KMD は WDDM 2.2 を報告する。
2. **メモリセグメント分離**：
   - **Segment 2（128 MiB 連続 VidMem・`MmWriteCombined`・4 GiB 未満優先）**：MDP `VIG0` が物理バイパス（Apps SMMU CB4）で直接スキャンアウトするプライマリサーフェス用。
   - **Aperture セグメント（最大 2 GiB 動的 PFN テーブル・非キャッシュ WC、1 GiB / 256 MiB フォールバック）**：Mesa Turnip の一般 BO（テクスチャ・バッファ・コマンドストリーム、単一 BO も最大 2 GiB まで許可）用。プライマリ用の連続 VidMem 枯渇を防ぐ。
3. **非同期 VSync-ISR W-4b Flip**：コマンドモード OLED の VSync 割り込みに同期して `VIG0_SSPP_SRC0_ADDR` + `CTL_0_FLUSH` を非ブロッキングで発行し、次フレーム完了割り込みでフリップ完了を通知することで 57〜59 Hz を維持する。
4. **4320B 非整列スキャンアウトピッチ対応**：1080×2400×4B の `pitch = 4320` は Adreno の 64B 整列に合わないため、Turnip のインターリーブ整列コピー（16-bit MRT 境界内）＋ 64 KiB `CP_INDIRECT_BUFFER_CHAIN` 分割と、`epiumd_vk` の 64B 整列ステージングリングで対応する。
5. **安全設計とフェイルセーフ**：
   - **2 ストライク自動降格**：`EpiWddmMode=3` 起動時に 15 秒正常稼働できなければカウントを増やし、2 回連続失敗で表示専用モード（`WddmMode=0`）へ自動降格。
   - **UMD 自動 WARP 退避**：起動時に実 GPU ジョブを 1 回プローブし、失敗や `VK_ERROR_DEVICE_LOST` 時はブラックアウトや BSOD を起こさず WARP へ退避する。
   - **1 ブート 1 GMU 起動ルール（現行）**：コールド RSCC 前提のため `REG_OPTION_VOLATILE` の `BootState\GpuStarted` で同一ブート内の再初期化を防止（`W-7` PEP0 連携で解消予定）。
6. **100% OSS と外部ファームウェアの分離**：リポジトリ内のコードはすべて MIT / MS-PL（詳細：[CREDITS.md](../CREDITS.md)）。実行時のみ端末の `C:\Epinephrine\fw\` から Qualcomm 署名済みファームウェア（`a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.elf`）を読み込む。

---

## 3. ソースディレクトリ構成

| パス | 役割 |
|---|---|
| `src/epinephrine/` | `Epinephrine.sys` KMD 本体（MS-PL 土台 `bdd*.cxx` + MIT 新規実装 `epi_*.cxx`, `wddm/*.inc`, `gmu/*.inc`, `runtime/*.inc`, `probes/*.inc`） |
| `src/epinephrine/umd/` | `epiumd.dll`（WDDM 2.0 UMD ルーター、`epiumd_warp.inc` WARP バックエンド、`epi_umd_pm4.hxx`） |
| `src/epinephrine/umd_vk/` | `epiumd_vk.dll`（D3D11 → `dxbc-spirv` → Vulkan 1.3 UMD：`epiumd_vk_entry.cpp`, `epiumd_vk_dev.cpp`, `epiumd_vk_dxbc.cpp`, `epiumd_vk_fmt.h`） |
| `src/turnip/` | Mesa Turnip Windows ARM64 バックエンド（`tu_knl_epinephrine.cc`, `patches/mesa-win-arm64-epinephrine.patch`, `build_turnip_arm64.cmd`）。詳細：[src/turnip/README.md](../src/turnip/README.md) |
| `src/dxvk/` | DXVK v3.2.1 ARM64 パッチ＆ビルド定義。詳細：[src/dxvk/README.md](../src/dxvk/README.md) |
| `platform/` | UEFI DSDT 差分・プラットフォーム設定マニフェスト（[platform/MANIFEST.md](../platform/MANIFEST.md)） |
| `tools/` | ビルド／署名スクリプト（`build_epinephrine.ps1`, `sign_epinephrine.ps1`）、ホスト単体テスト（`tools/smmu_test/` 全 12 スイート）、実機検証ツール（`epiprobe`, `epivkprobe`, `epid3d11demo`） |

※ `src/epinephrine/` 配下の `.inc` ファイルは、親 `.cxx`（`epi_wddm.cxx` / `epi_gmu.cxx` 等）から定義順に `#include` されるため単独コンパイルしません。

---

## 4. 拡張性（他 Adreno / Snapdragon WoA 端末への横展開）

- **そのまま汎用的に使える層（約 7 割）**：
  - `epiumd_vk.dll`（標準 Vulkan 1.3 + GPU VA インポート拡張 1 個のみ）、Mesa Turnip（Adreno 6xx / 7xx / 8xx 対応済み）、`tu_knl_epinephrine.cc`、および KMD の WDDM 2.2 枠組み（VidPn / VidMm / Paging / Fence / W-5 パイプライン）。
- **現在 SM7325 / Adreno 642L（Nothing Phone (1)）固定の層（プロファイル化対象）**：
  - GMU / GPU_CC / RSCC のベースアドレス・OPP テーブル・ファームウェア名（`a660_*`）
  - Adreno SMMU の Context Bank / Stream ID
  - MDP `VIG0` / DSI / パネル固有設定（1080×2400 コマンドモード OLED・DSC）
  - INF デバイス名・ACPI HID（`ACPI\AKAT0001`）

これらを SoC／ボードプロファイルテーブルへ切り出せば、同じ Adreno 6xx（SM8250 / SM8350 等）や Adreno 7xx（8 Gen 1〜3）の他 WoA 端末へ 1 本のドライバ基盤で横展開できる構成です。
