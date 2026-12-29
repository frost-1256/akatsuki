# Akatsuki Project

Nothing Phone (1)（`spacewar` / SM7325 / Qualcomm Adreno 642L）上の **Windows 11 ARM64** 向けに、リバースエンジニアリングと公開ハードウェア記述に基づきゼロから独自開発している 100% オープンソースの **WDDM 2.2 ディスプレイ・GPU ドライバ（`Epinephrine Adreno 642L`）** および **Mesa Turnip Vulkan 1.3 / Direct3D 11 ユーザーモードスタック** です。

## 現在の到達点（2026-12-27 / `v20.0.2.195`）

- **Phase 1〜4 主要マイルストーン達成（`origin/main` 反映済み）**：
  - コールドブートから **Adreno 642L 直起動の 60 / 90 / 120 Hz 動的リフレッシュレート対応 DWM 合成**（`Epinephrine.sys` WDDM 2.2 + `epiumd.dll` + `epiumd_vk.dll` (`dxbc-spirv`) + Mesa Turnip `vulkan_freedreno.dll` + 687 Mbps/lane DSI PLL ブースト + 非同期ゼロコピー MDP Flip）。
  - OS 全体での Adreno デフォルト稼働（D3D11 FL 11_0 38/38 PASS、2 GB 動的 GPU アパーチャ、GMU DVFS、ハードウェア GPU IRQ、W-7a ウォーム再起動＆TDR 復帰、W-7b-1 0 nit OLED 消灯復帰）。
  - **ディスク永続化 `VkPipelineCache` ＋ KMD W-2b `SlowSubmit` 解消**（`v20.0.2.195`：TLB フラッシュごとの不要なレジストリ同期フラッシュを廃止し W-2b 平均 0.19 ms・`SlowSubmit` 0 件、アプリ／DWM／AppContainer ごとのパイプラインキャッシュ永続化）。
  - 独立 Vulkan 1.3 + Win32 WSI（`epivkprobe` 194.9 FPS）および DXVK v3.2.1（88.2 FPS）も実機確認済み。
- **残マイルストーン**：MDSS GDSC 完全遮断コールド復帰（`W-7b-2`）、FL 11_1＋Sparse VMA、Vulkan WSI/ICD 常設＋`vkd3d-proton`、ネイティブ WDDM D3D12（Phase 5）、**Akatsuki 汎用化（マルチ SoC／他 Adreno 6xx・7xx・8xx WoA 端末対応、Phase 6）**。

## ドキュメント案内（まずこの 4 本だけ読めば OK）

| ドキュメント | 内容 |
|---|---|
| [docs/ROADMAP.md](docs/ROADMAP.md) | **ロードマップ & マイルストーン正本**（`M0〜M5` / `W-1〜W-7` / `Phase 1〜5` の統合対応表と進捗） |
| [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) | **アーキテクチャ & ソース構成**（KMD / `epiumd_vk` / Turnip / ハード設計 / 他機種拡張性） |
| [docs/INSTALL_GUIDE.md](docs/INSTALL_GUIDE.md) | **ドライバのビルド・署名・導入・運用ガイド**（EWDK/LLVM ビルド、強制バインド、ACL、`EpiWddmMode`/`umd.cfg`） |
| [platform/MANIFEST.md](platform/MANIFEST.md) | **ドライバのプラットフォーム依存一覧**（UEFI/ACPI `AKAT0001`・署名・FW blob・`W-7` PEP0） |

- 個別ビルド手順：[src/turnip/README.md](src/turnip/README.md)（Mesa Turnip）、[src/dxvk/README.md](src/dxvk/README.md)（DXVK）
- 権利・出典：[CREDITS.md](CREDITS.md)、[src/epinephrine/UPSTREAM.md](src/epinephrine/UPSTREAM.md)
- 過去の調査ログ・実機試験記録：[docs/archive/README.md](docs/archive/README.md)

## クイック開発コマンド（PC ホスト側）

```powershell
# 1. ホスト単体テスト（全 12 スイート、端末接続不要、EWDK を H:\ にマウント）
cmd /c tools\smmu_test\build.cmd H

# 2. KMD + epiumd.dll ARM64 Release ビルド（スタック検査・IRQ 配置検査込み）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 -Configuration Release

# 3. epiumd_vk.dll ARM64 ビルド
cmd /c src\epinephrine\umd_vk\build_epiumd_vk.cmd

# 4. テスト署名
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_epinephrine.ps1 -Configuration Release
```

## ライセンス

- 本プロジェクトで新規に作成したコード（KMD 拡張部、`epiumd.dll`、`epiumd_vk.dll`、`tu_knl_epinephrine.cc`、テスト群）は **MIT License**（[LICENSE](LICENSE)）。
- WDK サンプル KMDOD 由来の土台ファイル（`src/epinephrine/` 一部）は **Microsoft Public License (MS-PL)**（[src/epinephrine/LICENSE-MSPL.txt](src/epinephrine/LICENSE-MSPL.txt)）。
- プロプライエタリなファームウェア（`a660_gmu.bin` 等）・証明書秘密鍵・パスワード類はリポジトリに含めません。詳細は [CREDITS.md](CREDITS.md)。
