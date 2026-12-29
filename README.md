# Akatsuki Project

Nothing Phone (1)（`spacewar` / SM7325 / Qualcomm Adreno 642L）上の **Windows 11 ARM64** 向けに、リバースエンジニアリングと公開ハードウェア記述に基づきゼロから独自開発している 100% オープンソースの **WDDM 2.2 ディスプレイ・GPU ドライバ（`Epinephrine Adreno 642L`）** および **Mesa Turnip Vulkan 1.3 / Direct3D 11 ユーザーモードスタック** です。

## 現在の到達点（2026-12-29 / `v20.0.2.198`）

- **Phase 1〜6 主要マイルストーンを実機 Adreno 642L で達成（`origin/main` 反映）**：
  - コールドブートから **Adreno 642L 直起動の 60 / 90 / 120 Hz 動的リフレッシュレート対応 DWM 合成**（`Epinephrine.sys v20.0.2.198` WDDM 2.2 + `epiumd.dll` + `epiumd_vk.dll` (`dxbc-spirv`) + Mesa Turnip `vulkan_freedreno.dll` + 687 Mbps/lane DSI PLL ブースト + 非同期ゼロコピー MDP Flip）。
  - **D3D11 FL 11_1（`epid3dtest` 44/44 FULL PASS）＋ Turnip Sparse VMA（`epivkprobe --sparse-test` PASS）**：`epiumd_vk.dll` の FL 11_1 拡張（CB オフセット・LogicOp・64 UAV・ClearView・`VK_EXT_multisampled_render_to_single_sampled` TIR）および KMD `ZeroInPteSupported=1` / Turnip `D3DKMT{Reserve,Update}GpuVirtualAddress` による 64 KiB タイル動的バインド／リマップを実機検証済み。
  - **OS 全体 Vulkan 1.3 ICD & Win32 WSI 常設 ＋ `vkd3d-proton v3.2`（D3D12 / SM 6.0）**：環境変数ゼロでのシステム標準 Vulkan 1.3 ICD（`deviceLUIDValid=1`、`FIFO` 58.6 FPS / `IMMEDIATE` 331.4 FPS / `MAILBOX` 329.2 FPS、10 回リサイズ GDI リーク 0）と、無改変 `vkd3d-proton v3.2` による DXIL SM 6.0 三角形ビット完全一致・Compute `1024/1024`・DXGI SwapChain **116.1 FPS** を実機達成。
  - **Phase 5（`M5.0`〜`M5.3` コア）ネイティブ WDDM 2.2 D3D12 UMD（`epiumd12_vk.dll` / `OpenAdapter12` + `dxil-spirv`）実機 PASS**：`vkd3d-proton` 不使用・**Windows 11 標準 `C:\Windows\System32\d3d12.dll` + `d3d12core.dll` + `dxgi.dll` 経由**で `epiumd.dll!OpenAdapter12` → `epiumd12_vk.dll` → `dxil-spirv` → Turnip → Adreno 642L を通し、SM 6.0 `device` / `clear_and_triangle`（ビット完全一致 `maxErr=(0,0,0)` `bgRows=512/512`）/ `compute_cs6`（`1024/1024` dwords 完全一致）を全件 PASS（既定 `D3d12Apps=` 空＝安全な WARP フォールバック維持）。
  - **Phase 6（`M6` マルチ SoC／パネル汎用化 6-1 & 6-2）実機 PASS**：`epi_soc_profile.hxx`（SM7325 実機 + SM8250/SM8350/SM8450/SM8550 参照プロファイル）と `epi_panel_profile.hxx`（RM692E5 + 汎用 UEFI GOP フォールバック）へ KMD をプロファイル駆動化し、Turnip との動的 `EPI_ESCAPE_QUERY_GPU_INFO`（`chip_id=0x06030500 gpu_id=635 gmem=512KB`）ハンドシェイクを実機確認済み。
  - **カーネル安定化・電源**：2 GB 動的 GPU アパーチャ、GMU DVFS、ハードウェア GPU IRQ、ディスク永続化 `VkPipelineCache`、リサイズ固着＆`sCR0` bit 16 修正（`v20.0.2.197`）、W-7a 温間再起動＆TDR 復帰、W-7b-1 0 nit OLED 消灯復帰、C0 FOD HBM Escape（`Op=3`）＋ W-7b-2 コールド再初期化基盤ヘッダ（ホストテスト 1,530/1,530 PASS）。
- **残マイルストーン**：MDSS GDSC 完全遮断コールド復帰の実機接続（`W-7b-2` C1〜C3）、`B2b` HW PRR 調査（`sparseResidency*`）、`M5.4` ネイティブ D3D12 実アプリ／SwapChain 拡大＆既定有効化、`M6` 実機マルチ SoC 端末検証。

## ドキュメント案内（まずこの 4 本だけ読めば OK）

| ドキュメント | 内容 |
|---|---|
| [docs/ROADMAP.md](docs/ROADMAP.md) | **ロードマップ & マイルストーン正本**（`M0〜M6` / `W-1〜W-7` / `Phase 1〜6` の統合対応表と進捗） |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | **アーキテクチャ & ソース構成**（KMD / `epiumd_vk` / Turnip / ハード設計 / 他機種拡張性） |
| [docs/INSTALL_GUIDE.md](docs/INSTALL_GUIDE.md) | **ドライバのビルド・署名・導入・運用ガイド**（EWDK/LLVM ビルド、強制バインド、ACL、`EpiWddmMode`/`umd.cfg`） |
| [platform/MANIFEST.md](platform/MANIFEST.md) | **ドライバのプラットフォーム依存一覧**（UEFI/ACPI `AKAT0001`・署名・FW blob・`W-7` PEP0） |

- 個別ビルド手順：[src/turnip/README.md](src/turnip/README.md)（Mesa Turnip）、[src/dxvk/README.md](src/dxvk/README.md)（DXVK）、[src/vkd3d/README.md](src/vkd3d/README.md)（`vkd3d-proton`）、[src/epinephrine/umd12_vk/README.md](src/epinephrine/umd12_vk/README.md)（ネイティブ D3D12 UMD `epiumd12_vk.dll`）
- 権利・出典：[CREDITS.md](CREDITS.md)、[src/epinephrine/UPSTREAM.md](src/epinephrine/UPSTREAM.md)
- 過去の調査ログ・実機試験記録：[docs/archive/README.md](docs/archive/README.md)

## クイック開発コマンド（PC ホスト側）

```powershell
# 1. ホスト単体テスト（全 17 スイート + mdss_cold 1,530 件、端末接続不要、EWDK を H:\ にマウント）
cmd /c tools\smmu_test\build.cmd H
cmd /c tools\edid_test\build_mdss_cold.cmd H

# 2. KMD + epiumd.dll ARM64 Release ビルド（スタック検査・IRQ 配置検査込み）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 -Configuration Release

# 3. epiumd_vk.dll（D3D11 FL 11_1）＆ epiumd12_vk.dll（ネイティブ D3D12 + dxil-spirv）ARM64 ビルド
cmd /c src\epinephrine\umd_vk\build_epiumd_vk.cmd
cmd /c src\epinephrine\umd12_vk\build_epiumd12_vk.cmd

# 4. テスト署名
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_epinephrine.ps1 -Configuration Release
```

## ライセンス

- 本プロジェクトで新規に作成したコード（KMD 拡張部、`epiumd.dll`、`epiumd_vk.dll`、`tu_knl_epinephrine.cc`、テスト群）は **MIT License**（[LICENSE](LICENSE)）。
- WDK サンプル KMDOD 由来の土台ファイル（`src/epinephrine/` 一部）は **Microsoft Public License (MS-PL)**（[src/epinephrine/LICENSE-MSPL.txt](src/epinephrine/LICENSE-MSPL.txt)）。
- プロプライエタリなファームウェア（`a660_gmu.bin` 等）・証明書秘密鍵・パスワード類はリポジトリに含めません。詳細は [CREDITS.md](CREDITS.md)。
