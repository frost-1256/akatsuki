# Akatsuki / Epinephrine ロードマップ & マイルストーン正本

最終更新：2027-01-01 / 基準バージョン：`v20.0.2.211`
検証環境：Nothing Phone (1)（`spacewar` / Adreno 642L）・Windows 11 ARM64 22H2 & 26H2（`26300.10253`）

構想マイルストーン（`M0`〜`M6`）、WDDM/KMD 立ち上げラダー（`W-1`〜`W-7`）、開発フェーズ（`Phase 1`〜`Phase 6`）の対応と進捗をこのファイルで一元管理します。過去フェーズの詳細な計測ログや実機試験記録は [docs/archive/](archive/README.md) を参照してください。

---

## 1. マイルストーン統合対応表

| フェーズ | 構想（`M`系） | 技術ラダー（`W`系） | 概要 | 状態 |
|---|---|---|---|---|
| Phase 1 | `M0`〜`M2` | `W-1`〜`W-6b-1` | 表示専用 KMD、WDDM 2.x ページング・MDP ゼロコピー Flip、PM4 IB1、Turnip Vulkan 1.3 + Win32 WSI、DXVK 初描画 | 完了 |
| Phase 2 | `M2+` / `M3` 前半 | `W-4b`（非同期）/ `W-5b` | 常時 WDDM 2.2 デスクトップ、`epiumd_vk.dll`（`dxbc-spirv` → Turnip）、60 Hz フル GPU DWM 合成 | 完了 |
| Phase 3 | `M3` / `M4` 前半 | — | OS 全体の Adreno 既定化（`VkApps=*`）、主要デスクトップ / UWP アプリ安定化、BugCheck `0x119`・`0x133` 根治 | 完了 |
| Phase 4 | `M3` 完了 / `M4` | `W-7a` / `W-7b` | GMU DVFS・GPU IRQ・60/90/120 Hz、Vulkan 1.3 ICD、`vkd3d-proton`、2 GB アパーチャ・Sparse/PRR、D3D11 FL 12_0 & D3D11VA、温間再起動・時間差 Deep Standby | 完了 |
| Phase 5 | `M5` | — | ネイティブ WDDM 2.2 D3D12 UMD（`epiumd12_vk.dll` / FL 12_0 / `dxil-spirv`）コア実装完了、実アプリ検証拡大と OS 既定化が進行中 | 進行中（`M5.4` 完了） |
| Phase 6 | `M6` | — | マルチ SoC / パネルプロファイル分離と動的ハンドシェイク完了（`spacewar` 検証済み）、他 Snapdragon 実機検証が進行中 | 進行中（基盤完了） |

---

## 2. 完了済みフェーズ（Phase 1〜4）

### Phase 1：`M0`〜`M2` / `W-1`〜`W-6b-1`（基礎立ち上げ・Turnip・DXVK）
- `M0` / `M1`（表示専用 KMD）：`ACPI\AKAT0001` バインド、PCFG/EDID、DSI 輝度制御、ハードウェア VSync を実装し、UEFI KEP IRM 修正（`Mu-Silicium` `200bed8`）で BugCheck `0x101` を解消。
- `W-1`〜`W-4b`（ページング・スキャンアウト）：プロセス別 GpuMmu ページテーブル（`W-2b`）、GPU FILL/COPY ページング＋IRQ モニタードフェンス（`W-3c`）、MDP `VIG0` 物理アドレス直接切替ゼロコピー Flip（`W-4b`）を確立。
- `W-5a`〜`W-6b-1` / `M2`（ユーザー PM4・Turnip・DXVK）：`CP_SET_PROTECTED_MODE(1)` 付きユーザー IB1 実行（`W-5a`）、LLVM 非依存の Windows ARM64 ネイティブ `vulkan_freedreno.dll`（Vulkan 1.3 + Win32 WSI）、DXVK 経由の D3D11 3D 描画を確立。

### Phase 2：常時 WDDM 2.2・60 Hz フル GPU DWM 合成（`v20.0.2.181`〜`v20.0.2.182`）
- 永続 WDDM 運用：2 ストライク自動降格付き `EpiWddmMode=3`、コールドブート自動 GMU 起動（`EpiGpuAuto=1`）、WARP 退避ルータ `epiumd.dll`（`Versions=4`）を導入し、アダプタ名を `Epinephrine Adreno 642L` に確定。
- `epiumd_vk.dll` & 非同期 Flip：`dxbc-spirv` → Turnip 変換、ゼロコピー GPU VA インポート（`VkImportEpinephrineGpuVaInfoEPI`）、ClearType デュアルソースブレンド、非同期 VSync-ISR `W-4b` Flip により 60 Hz フル GPU DWM 合成を達成。

### Phase 3：OS 全体の Adreno 既定化・実アプリ安定化（`v20.0.2.183`〜`v20.0.2.185`）
- OS 全体既定化（`VkApps=*`）：共有サーフェス同期、AppContainer / LPAC 権限対応、512 KiB ログローテーション（`ForceWarp=1` 退避スイッチ維持）により Edge・メモ帳・Windows Terminal・UWP の描画崩れとティアリングを解消。
- カーネル安定化：VidMm 仮想ページング `PrivKey` 識別で BugCheck `0x119` を、2 ノード構成（`EPI_WDDM_NODES=2`）とノード別プリエンプション/リセット追跡で BugCheck `0x133` を根治。

### Phase 4：高速化・Vulkan ICD・`vkd3d-proton`・`W-7` 電源・FL 12_0 & D3D11VA（`v20.0.2.186`〜`v20.0.2.211`）
- 高速化・低遅延化（Phase 4-1）：GMU 動的 DVFS（315 / 450 / 550 MHz、`EpiGpuPerfLevel` 切替可）、`CACHE_FLUSH_TS` ハードウェア GPU IRQ 起床、`epiumd_vk.dll` の 3 スロット非同期パイプライン・サブアロケータ（`EpiVkSubAllocator`）・`VkPipelineCache` ディスク永続化を実装。
- OS 標準 Vulkan 1.3 ICD & `vkd3d-proton`（Milestone A1 / A2）：`System32\vulkan_freedreno.dll` + `epinephrine_icd.arm64.json` 常設（[src/turnip/install_vulkan_icd.ps1](../src/turnip/install_vulkan_icd.ps1)）、`deviceLUIDValid=1`、Win32 WSI 3 Present モード（`FIFO` / `IMMEDIATE` / `MAILBOX`）、無改変 `vkd3d-proton v3.2`（SM 6.0、[src/vkd3d/README.md](../src/vkd3d/README.md)）対応を完了。
- `W-7a` 温間再起動・TDR 復帰（`v20.0.2.189`〜`v20.0.2.190`）：`a6xx_rpmh_start` による RSCC/PDC クリーン起床、TZ 認証済み ZAP の SMC 省略再利用（未認証時は fail-closed）、ブート単位 2 回上限の `GpuQuarantined` 隔離、非キャッシュ RAM 上のオフスクリーン自己診断（`EpiGpuOffscreenDiag=1`）を実装。稼働中 POST ドライバへの強制 PnP 置換は `dxgmms2` 側の `0x10E` を避けるため再起動運用を維持。
- `W-7b-1` / `W-7b-2` パネル消灯・時間差 Deep Standby（`v20.0.2.191`〜`v20.0.2.208`、[platform/MANIFEST.md](../platform/MANIFEST.md)）：Monitor D3/D0 の 0 nit OLED 消灯・復帰（`EpiPanelPower=1`）と FOD 用 `EPI_ESCAPE_PANEL_HBM`（`Op=3`、Admin/SYSTEM 限定・10 秒ウォッチドッグ）に加え、6 コンポーネント PoFx 連携と時間差 Deep Standby（`EpiDeepStandby=3` + `EpiDeepStandbyDelaySec=30`、短時間消灯は即復帰・設定秒数経過後に `disp_cc_mdss_core_gdsc` 遮断→フル再初期化）を確立。
- 60 / 90 / 120 Hz 動的リフレッシュ（`v20.0.2.194`）：RM692E5 DCS 切替と VidPn 3 モード（`EpiDynamicRefresh=1`）に加え、DSI PLL 出力分周を 1/2 → 1/1（687 Mbps/lane）へ引き上げる自動ロールバック付き `EpiDsiBoost=2` を導入。
- 2 GB アパーチャ・Sparse VMA / HW PRR（`v20.0.2.192` / `v20.0.2.206`）：動的 GPU アパーチャを 2 GB へ拡張（1 GB / 256 MB フォールバック）し、`ZeroInPteSupported=1` / `ReadOnlyMemorySupported=1` と SMMU-500 HW PRR（`prr=1`、ウォーム再起動跨ぎの永続 PRR ページ保持）を有効化。
- D3D11 FL 12_0・D3D11VA・26H2 安定化（`v20.0.2.209`〜`v20.0.2.211`）：FL 12_0 昇格（`epid3dtest` 45/45 PASS）、SoC 非依存 NV12 / `ID3D11VideoProcessor` / D3D11VA VP9・H.264・HEVC Main（`epivideotest` 8/8 PASS）、W-5a CB0 自動リカバリ、Turnip 遅延ゾンビ BO キュー、`System32\drivers\Firmware\Epinephrine` 優先読込（`C:\Epinephrine\fw\` フォールバック）、冗長フェンス/フラッシュ削減、UWP PLM / DXGI `Offer`・`Reclaim`・`TrimResidencySet` 後のレジデンシ自動復帰を完了。

---

## 3. Phase 5 / `M5`：ネイティブ WDDM 2.2 D3D12 UMD（進行中）

- 現在の到達状態（`M5.0`〜`M5.4` 実機 PASS）：
  - `vkd3d-proton` の `dxil-spirv` を `clang-cl /MT` で静的リンク（LLVM 不要、`KERNEL32.dll` 単独インポート）したネイティブ WDDM 2.2 D3D12 UMD（[src/epinephrine/umd12_vk/](../src/epinephrine/umd12_vk/README.md) `epiumd12_vk.dll`、Feature Level 12_0）と `epiumd.dll!OpenAdapter12` ルータを実装済み。
  - `C:\ProgramData\Epinephrine\umd.cfg` の `[umd] D3d12Apps=`（既定空＝非対象プロセスは安全に WARP フォールバック）および `ForceWarp=1` 強制退避で対象プロセスを制御。
  - Windows 11 22H2 & 26H2（`26300.10253`）標準の `C:\Windows\System32\d3d12.dll` + `d3d12core.dll` + `dxgi.dll` 経由で `Epinephrine Adreno 642L`（DDI `0022`, FL `12_0`, SM `6.0`, `WaveOps=1 [64..128]`, `Int64ShaderOps=1`）が起動し、実機 `epid3d12demo.exe --all` 6/6 ビット完全一致 PASS（`lost=0`）を確認済み。
- 残作業：
  - 実アプリ（DirectML / Dawn WebGPU / WinUI 等）での互換性検証拡大と、安全性確認後の OS 全体既定化。

---

## 4. Phase 6 / `M6`：マルチ SoC・パネル汎用化（進行中）

[docs/ARCHITECTURE.md](ARCHITECTURE.md) §4 および [docs/PORTING_GUIDE.md](PORTING_GUIDE.md) に基づき、SM7325 / Adreno 642L 固有部の分離と動的ハンドシェイクは `spacewar` 実機で完了しています。

- 現在の到達状態（Phase 6-1〜6-3 `spacewar` 実機完了）：
  - SoC / GPU プロファイル分離：`epi_soc_profile.hxx`（SM7325 実機プロファイル＋SM8250/A650・SM8350/A660・SM8450/A730・SM8550/A740 参照プロファイル）を導入し、`epi_gmu.cxx` / `epi_gpu.cxx` / `epi_smmu.cxx` / `epi_zap.cxx` / `gmu/hfi.inc` / `wddm/adapter.inc` をプロファイル駆動化。
  - KMD → Turnip 動的ハンドシェイク：読み取り専用 Escape `EPI_ESCAPE_QUERY_GPU_INFO`（`Op=4`、128 B 固定 ABI、AppContainer/LPAC 許可）を実装し、`tu_knl_epinephrine.cc` の `0x06030500` ハードコードを撤廃（`chip_id` / `gpu_id` / `gmem` の動的取得を確認済み）。
  - ディスプレイ抽象化と動的プロファイル選択：`epi_panel_profile.hxx`（RM692E5＋汎用 UEFI GOP フォールバック）および `epi_profile_select.hxx` による起動時プロファイル選択と移植手順書（[docs/PORTING_GUIDE.md](PORTING_GUIDE.md)）を整備済み。
- 残作業：
  - 他 Snapdragon（Adreno 6xx / 7xx / 8xx）搭載 WoA 実機での持ち込み検証。
