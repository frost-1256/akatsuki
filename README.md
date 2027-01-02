# Akatsuki Project

Nothing Phone (1)（`spacewar` / SM7325 / Qualcomm Adreno 642L）上の **Windows 11 ARM64** 向けに、リバースエンジニアリングと公開ハードウェア記述に基づきゼロから独自開発している 100% オープンソースの **WDDM 2.2 ディスプレイ・GPU ドライバ（`Epinephrine Adreno 642L`）** および **Mesa Turnip Vulkan 1.3 / Direct3D 11 ユーザーモードスタック** です。

## 現在の到達点（2027-01-01 / `v20.0.2.211`）

- **Windows 11 ARM64 22H2 & 26H2（`26300.10253`）実機 Adreno 642L で検証済み**：
  - コールドブートから **Adreno 642L 直起動の 60 / 90 / 120 Hz 動的リフレッシュレート対応 DWM 合成**（`Epinephrine.sys v20.0.2.211` WDDM 2.2 + `epiumd.dll` + `epiumd_vk.dll` (`dxbc-spirv`) + `epiumd12_vk.dll` (`dxil-spirv`) + Mesa Turnip `vulkan_freedreno.dll` + 687 Mbps/lane DSI PLL ブースト + 非同期ゼロコピー MDP Flip）。
  - **D3D11 FL 12_0（`epid3dtest` 45/45 PASS）＋ D3D11VA ハードウェアデコード／VideoProcessor（`epivideotest` 8/8 PASS）**：`epiumd_vk.dll` で FL 12_0・SoC 非依存 NV12 / `ID3D11VideoProcessor` / D3D11VA（VP9・H.264・HEVC Main）に対応し、UWP PLM サスペンドや DXGI `Offer`/`Reclaim`/`TrimResidencySet` 後の KMD レジデンシ自動復帰を実装。
  - **OS 全体 Vulkan 1.3 ICD & Win32 WSI ＋ Turnip Sparse VMA & SMMU HW PRR（`epivkprobe --sparse-prr-test` 4/4 PASS）**：システム標準 Vulkan 1.3 ICD（`deviceLUIDValid=1`、`FIFO` / `IMMEDIATE` / `MAILBOX`、遅延ゾンビ BO キュー）、`ZeroInPteSupported=1` ＆ Adreno SMMU HW PRR（`prr=1`）および `vkd3d-proton v3.2`（D3D12 / SM 6.0）を実機確認済み。
  - **Phase 5（`M5.0`〜`M5.4`）ネイティブ WDDM 2.2 D3D12 UMD（`epiumd12_vk.dll` / FL 12_0 / `OpenAdapter12` + `dxil-spirv`）**：Windows 11 標準 `d3d12.dll` + `d3d12core.dll` + `dxgi.dll` 経由で `epid3d12demo --all` **6/6 ビット完全一致 PASS**（既定 `D3d12Apps=` 空＝安全な WARP フォールバック維持）。
  - **Phase 6（`M6` マルチ SoC／パネル汎用化 6-1〜6-3）実機 PASS**：`epi_soc_profile.hxx` / `epi_panel_profile.hxx` / `epi_profile_select.hxx` による動的プロファイル選択と Turnip `EPI_ESCAPE_QUERY_GPU_INFO` ハンドシェイクを実機検証済み。
  - **カーネル安定化・電源（`v20.0.2.209`〜`v20.0.2.211`）**：2 GB 動的 GPU アパーチャ、GMU DVFS（アイドル降圧 1500 ms・定期診断 250 ms/30 s 調整）、ハードウェア GPU IRQ、W-5a アクティブ時の冗長 W-3b-2 フェンス省略、揮発性 `EpiDiag` の `ZwFlushKey` 削除＆定常監視 5 秒化、W-5a CB0 自動リカバリ、`System32\drivers\Firmware\Epinephrine` 優先読込（旧 `C:\Epinephrine\fw\` フォールバック付き）、W-7a 温間再起動＆TDR 復帰、W-7b-1 0 nit OLED 消灯復帰、および **W-7b-2 時間差 Deep Standby（`EpiDeepStandby=3` + `EpiDeepStandbyDelaySec=30`、GDSC 遮断→コールド復帰）**を 22H2・26H2 双方で実機確認済み。
- **残マイルストーン**：`M5` ネイティブ D3D12 実アプリ互換検証拡大＆OS 既定化、`M6` 他 Snapdragon SoC 実機検証。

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

- 本プロジェクトで新規に作成したコード（KMD 拡張部、`epiumd.dll`、`epiumd_vk.dll`、`tu_knl_epinephrine.cc`、テスト群）は **MIT License**（[LICENSE](LICENSE)）。
- WDK サンプル KMDOD 由来の土台ファイル（`src/epinephrine/` 一部）は **Microsoft Public License (MS-PL)**（[src/epinephrine/LICENSE-MSPL.txt](src/epinephrine/LICENSE-MSPL.txt)）。
- プロプライエタリなファームウェア（`a660_gmu.bin` 等）・証明書秘密鍵・パスワード類はリポジトリに含めません。詳細は [CREDITS.md](CREDITS.md)。
