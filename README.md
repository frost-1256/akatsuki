# Akatsuki Project

Nothing Phone (1)（`spacewar` / SM7325 / Qualcomm Adreno 642L）上の Windows 11 ARM64 向けに、公開ハードウェア記述とリバースエンジニアリングから独自実装したオープンソースの WDDM 2.2 ディスプレイ・GPU ドライバ（`Epinephrine Adreno 642L`）および Mesa Turnip Vulkan 1.3 / Direct3D 11・12 ユーザーモードスタックです。

## 現在の到達点（`v20.0.2.211`）

Windows 11 ARM64 22H2 および 26H2（`26300.10253`）実機 Adreno 642L で検証済みです。

| 領域 | 状態 | 対応内容 |
|---|---|---|
| Display & WDDM 2.2 | 実機稼働中 | コールドブート直起動の 60 / 90 / 120 Hz 動的リフレッシュ（687 Mbps/lane DSI PLL ブースト）と非同期ゼロコピー MDP Flip による DWM 合成 |
| D3D11 & D3D11VA | 実機稼働中 | `epiumd_vk.dll`（`dxbc-spirv`）による FL 12_0、NV12 / `ID3D11VideoProcessor` / D3D11VA（VP9・H.264・HEVC Main）、UWP PLM / DXGI Trim 後のレジデンシ自動復帰 |
| Vulkan 1.3 & Turnip | 実機稼働中 | システム標準 Vulkan 1.3 ICD & Win32 WSI、2 GB 動的 GPU アパーチャ、Turnip Sparse VMA & SMMU HW PRR（`prr=1`）、`vkd3d-proton v3.2`（SM 6.0） |
| Native D3D12 FL 12.0 | 選択有効化 | `epiumd12_vk.dll`（`OpenAdapter12` + `dxil-spirv`）による標準 `d3d12.dll` 経由の FL 12_0 描画（既定は `D3d12Apps=` 指定プロセスのみ、他は WARP 退避） |
| Power & Deep Standby | 実機稼働中 | GMU 動的 DVFS、ハードウェア GPU IRQ、CB0 自動リカバリ、温間再起動・TDR 復帰、0 nit OLED 消灯、時間差 Deep Standby（`EpiDeepStandby=3`、GDSC 遮断→復帰） |
| Multi-SoC Profiles | `spacewar` 完了 | SoC / パネルプロファイル分離（`epi_soc_profile.hxx` / `epi_panel_profile.hxx`）と Turnip `EPI_ESCAPE_QUERY_GPU_INFO` 動的ハンドシェイク |

残マイルストーン：ネイティブ D3D12（`M5`）の実アプリ互換検証拡大と OS 既定化、および他 Snapdragon SoC 実機（`M6`）での持ち込み検証。

## ドキュメント案内（まずこの 4 本だけ読めば OK）

| ドキュメント | 内容 |
|---|---|
| [docs/ROADMAP.md](docs/ROADMAP.md) | ロードマップ & マイルストーン正本（`M0〜M6` / `W-1〜W-7` / `Phase 1〜6` の対応表と進捗） |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | アーキテクチャ & ソース構成（KMD / `epiumd_vk` / Turnip / ハード設計 / 他機種拡張性） |
| [docs/INSTALL_GUIDE.md](docs/INSTALL_GUIDE.md) | ビルド・署名・導入・運用ガイド（EWDK/LLVM ビルド、強制バインド、ACL、`EpiWddmMode` / `umd.cfg`） |
| [platform/MANIFEST.md](platform/MANIFEST.md) | プラットフォーム依存一覧（UEFI/ACPI `AKAT0001`・署名・FW blob・`W-7` PEP0） |

- 個別ビルド手順：[src/turnip/README.md](src/turnip/README.md)（Mesa Turnip）、[src/dxvk/README.md](src/dxvk/README.md)（DXVK）、[src/vkd3d/README.md](src/vkd3d/README.md)（`vkd3d-proton`）、[src/epinephrine/umd12_vk/README.md](src/epinephrine/umd12_vk/README.md)（ネイティブ D3D12 UMD `epiumd12_vk.dll`）
- 権利・出典：[CREDITS.md](CREDITS.md)、[src/epinephrine/UPSTREAM.md](src/epinephrine/UPSTREAM.md)
- 過去の調査ログ・実機試験記録：[docs/archive/README.md](docs/archive/README.md)

## クイック開発コマンド（PC ホスト側）

```powershell
# 1. ホスト単体テスト（全 18 スイート + mdss_cold 1,881 件×2、端末接続不要、EWDK を H:\ にマウント）
cmd /c tools\smmu_test\build.cmd H
cmd /c tools\edid_test\build_mdss_cold.cmd H

# 2. KMD + epiumd.dll ARM64 Release ビルド（スタック検査・IRQ 配置検査込み）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 -Configuration Release

# 3. epiumd_vk.dll（D3D11 FL 12_0 / D3D11VA）＆ epiumd12_vk.dll（ネイティブ D3D12 FL 12_0 + dxil-spirv）ARM64 ビルド
cmd /c src\epinephrine\umd_vk\build_epiumd_vk.cmd
cmd /c src\epinephrine\umd12_vk\build_epiumd12_vk.cmd

# 4. テスト署名
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_epinephrine.ps1 -Configuration Release
```

## ライセンス

- 本プロジェクトで新規に作成したコード（KMD 拡張部、`epiumd.dll`、`epiumd_vk.dll`、`epiumd12_vk.dll`、`tu_knl_epinephrine.cc`、テスト群）は MIT License（[LICENSE](LICENSE)）。
- WDK サンプル KMDOD 由来の土台ファイル（`src/epinephrine/` 一部）は Microsoft Public License (MS-PL)（[src/epinephrine/LICENSE-MSPL.txt](src/epinephrine/LICENSE-MSPL.txt)）。
- プロプライエタリなファームウェア（`a660_gmu.bin` 等）・証明書秘密鍵・パスワード類はリポジトリに含めません。詳細は [CREDITS.md](CREDITS.md)。
