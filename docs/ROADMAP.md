# Akatsuki / Epinephrine ロードマップ & マイルストーン正本

最終更新：2026-12-26（基準：Phase 2 完了・`v20.0.2.182` `Epinephrine Adreno 642L`）

これまで文書ごとに散らばっていた **3 系統の呼び名**（`M0〜M5` 構想マイルストーン、`W-1〜W-7` WDDM/KMD 立ち上げラダー、`Phase 1〜5` 現行開発フェーズ）を、この 1 ファイルに統合して管理します。

---

## 1. マイルストーン統合対応表

| 現行フェーズ | 構想（`M`系） | 技術ラダー（`W`系） | 概要 | 状態 |
|---|---|---|---|---|
| **Phase 1** | `M0` / `M1` / `M2` | `W-1` 〜 `W-6b-1` | 仕様統合、表示専用 KMD、WDDM 2.x ページング/IRQ/MDP ゼロコピー Flip、PM4 IB1、3D 初描画、Turnip Vulkan 1.3 + Win32 WSI、DXVK 煙試験 | ✅ **完了** |
| **Phase 2** | `M2+` / `M3` 前半 | `W-4b(非同期)` / `W-5b` | 常時 WDDM 2.2 デスクトップ化、`epiumd_vk.dll`（`dxbc-spirv` → Turnip）、Adreno 642L 直起動の **60 Hz フル GPU DWM 合成**（`v20.0.2.182`） | ✅ **完了** |
| **Phase 3** | `M3` / `M4` 前半 | — | OS 全体での Adreno デフォルト化（`VkApps=*`）、実アプリ不具合修正（Edge / メモ帳 / Windows Terminal / UWP / SMMU Fault）、ティアリング解消、D3 復帰 | 🔧 **進行中** |
| **Phase 4** | `M3` 完了 / `M4` | **`W-7`**（PEP0 電源） | 高速化（GMU DVFS 500MHz+・非同期パイプライン化・オーバーヘッド削減）、Vulkan WSI/ICD 本整備、**`vkd3d-proton`（D3D12）**、`W-7` PEP0/PoFx 電源連携、GPU メモリ 1〜2 GB、FL 11_1、adb 風開発環境 | 📋 **計画済み** |
| **Phase 5** | **`M5`** | — | ネイティブ WDDM D3D12 UMD（`epiumd12_vk.dll` / `OpenAdapter12` + `dxil-spirv`）を Epinephrine 本体に統合 | 🏁 **将来目標** |

---

## 2. 完了済みマイルストーン（Phase 1〜2）

### Phase 1：`M0`〜`M2` / `W-1`〜`W-6b-1`（基礎立ち上げ・初描画・Turnip・DXVK）
- **M0 / M1（表示専用 KMD）**：`ACPI\AKAT0001` バインド、PCFG/EDID、DSI 輝度制御、ハードウェア VSync、UEFI KEP IRM スタブの BugCheck `0x101` 根治（`Mu-Silicium` `main` / `200bed8`）。
- **W-1〜W-3c（WDDM・SMMU・GPU ページング）**：VidMm ページング、プロセス別 GpuMmu ページテーブル（`W-2b`）、GPU FILL/COPY ページング＋IRQ モニタードフェンス（`W-3c`：2.34 GiB・1,109 フェンス・エラー 0）。
- **W-4a / W-4b（スキャンアウト）**：GPU 2D-blit スキャンアウト（`W-4a`）および MDP `VIG0` 物理アドレス直接切替ゼロコピー Flip（`W-4b`）。
- **W-5a / W-5b / W-6a（ユーザーモード PM4・D3D11 初 3D）**：`CP_SET_PROTECTED_MODE(1)` 付きユーザー IB1 実行（`W-5a`）、D3D11 2D/3D 初三角形描画（`W-5b` / `W-6a`：`maxErr=(0,0,0)`）。
- **M2 / W-6b-1（Mesa Turnip Vulkan 1.3 + Win32 WSI）**：Windows ARM64 ネイティブ `vulkan_freedreno.dll`（LLVM ゼロ）、`vulkan-1.dll` ICD 認識、`epivkprobe` 194.9 FPS（`gmem`/`sysmem` 完全一致）。
- **M3 煙試験（DXVK v3.2.1）**：`epid3d11demo`（6 色回転 3D キューブ）で 800/800 フレーム・88.2 FPS・5,203 IB1・エラー 0。

### Phase 2：常時 WDDM 2.2 ＋ 60 Hz フル GPU DWM 合成（`v20.0.2.181`〜`v20.0.2.182`）
- **永続 WDDM（`EpiWddmMode=3`）＋ 2 ストライク自動フォールバック**、コールドブート自動 GMU 起動（`EpiGpuAuto=1`）、WARP フォールバック付き `epiumd.dll`（`Versions=4`）。
- **`epiumd_vk.dll`（WDDM 2.0 D3D11 → `dxbc-spirv` → Turnip）**：ゼロコピー GPU VA インポート（`VkImportEpinephrineGpuVaInfoEPI`）、ClearType デュアルソースブレンド、`A8_UNORM` 出力リライト、64B 整列ステージングリング、実 GPU ジョブプローブ＋自動 WARP 退避。
- **非同期 VSync-ISR W-4b Flip & W-2b GMU ウェイク**：110 ms ストールと 30 fps 頭打ちを ETW で特定・根治し、実機 3 アプリ同時負荷（`dwm.exe` + `Taskmgr.exe` + `epid3d11demo.exe`）で **57.1 flips/s（平均 4.3 ms）・455〜523 jobs/s・p99 < 4 ms・失敗/スキップ/タイムアウト/BSOD すべて 0** を達成。
- **アダプタ名**：`Epinephrine Adreno 642L`（`v20.0.2.182`、`origin/main` 反映済み）。

---

## 3. 進行中：Phase 3（OS 全体での Adreno デフォルト化 & 実アプリ安定化）

1. **実機で発見した実アプリ／GPU バグの根治**
   - `epiprobe.exe` `D3D11 res buffer` で発生した Adreno SMMU Level-3 Read Fault（`FSR=0x80000402`, `FAR=0x92D000`）。
   - **Microsoft Edge**（ANGLE D3D11 / Skia）の `backend_format.isValid()=0` GPU プロセスクラッシュ。
   - **メモ帳（WinUI 3）** の左上縦縞ゴミ、**Windows Terminal** のクライアント黒画面、直後の `dwm.exe` `0xc00001ad` 再起動。
2. **OS 全体デフォルト化（`VkApps=*`）と DDI 補完**
   - `epiumd.cpp` の既定を Adreno 駆動にし、AppContainer / LPAC サンドボックス（Edge / UWP / 設定）からも確実に動作させる（`ForceWarp=1` 等の非常退避スイッチは維持）。
   - `umd.log` の 512 KiB ローテーション、`UploadSubresourceData` の 3D `depthPitch` 対応。
3. **表示品質・電源・仕上げ**
   - ウィンドウアプリ（`epid3d11demo.exe` 等）の `DISCARD` ティアリング解消。
   - 負荷時に稀に出る 50〜100 ms ヒッチの調査・軽減、ディスプレイ消灯（D3）→ 復帰（D0）の検証。

---

## 4. 今後の計画：Phase 4（高速化・`vkd3d-proton`・`W-7` 電源・開発環境）

1. **Vulkan WSI & ICD 本整備（`W-6b-1` の発展）**
   - フル GPU DWM 環境下での `VK_KHR_win32_surface` / `VK_KHR_swapchain` と標準 `vulkan-1.dll` + `epinephrine_icd.arm64.json` をシステム全体で常設し、ネイティブ Vulkan アプリ・エミュレータ・DXVK・`vkd3d-proton` の共通基盤にする。
2. **`vkd3d-proton`（Direct3D 12 → Vulkan）導入**
   - Turnip 上で `vkd3d-proton`（`d3d12.dll` + `d3d12core.dll`）を動かし、D3D12 アプリ／ゲームに対応（Prism 上の x64 ゲーム向けに ARM64EC 化も検討）。
3. **高速化・レスポンス改善（体感の重さを解消）**
   - **GMU クロック／メモリ帯域引き上げ（DVFS）**：起動時固定の `315 MHz / BW 0` から Adreno 642L 定格上限（`490〜550+ MHz`）へ解放（サーマル安全付き）。
   - **`epiumd_vk.dll` の非同期パイプライン化**：フレームごとの CPU 同期待ち（`SubmitAndWait`）をマルチフレーム並列実行＋GPU フェンス同期へ刷新。
   - **オーバーヘッド削減**：ログのデフォルト静音化（エラー時のみ）、重複 GPU プローブの削減、共有サーフェスのリニア⇔タイルコピー最小化。
4. **`W-7`：PEP0 / PoFx GPU 電源モデル連携**（[platform/MANIFEST.md](../platform/MANIFEST.md)）
   - 現在の直接 `GPU_CC` / `RSCC` 制御から Windows 標準の PEP0 / PoFx 電源モデルへ移行し、スリープ復帰・温間 GMU 再起動（1 ブート 1 GMU 制限の解消）・TDR 復旧を実現する。
5. **GPU メモリ拡張 & D3D11 FL 11_0 / 11_1 フル対応**
   - GPU Aperture を `256 MB` → `1〜2 GB` へ拡張（＋ Sparse VMA）。
   - Compute Shader（CS）/ UAV / Geometry Shader / Tessellation / MSAA / Indirect Draw を `epiumd_vk.dll` に追加。

---

## 5. 将来目標：Phase 5 / `M5`（ネイティブ WDDM D3D12 UMD）

- `vkd3d-proton` の **`dxil-spirv`** を Epinephrine 本体の WDDM D3D12 UMD（`epiumd12_vk.dll` / `OpenAdapter12`）に組み込み、個別 DLL 配置なしで OS 全体の D3D12 アプリをネイティブに Adreno で実行する。
