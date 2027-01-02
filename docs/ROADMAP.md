# Akatsuki / Epinephrine ロードマップ & マイルストーン正本

最終更新：2027-01-01（基準：**`v20.0.2.211`** — **Windows 11 ARM64 22H2 & 26H2 (`26300.10253`) 実機 Adreno 642L 検証済み**：A1 OS 全体 Vulkan 1.3 ICD/WSI・A2 `vkd3d-proton v3.2` D3D12・D3D11/D3D12 **FL 12_0**（`epid3dtest` **45/45** / `epid3d12demo --all` **6/6 ビット完全一致**）・B2a/B2b Turnip Sparse VMA + SMMU HW PRR (`prr=1`, `epivkprobe --sparse-prr-test` **4/4**)・SoC 非依存 D3D11VA VP9/H.264/HEVC Main & `ID3D11VideoProcessor`（`epivideotest` **8/8**）・`W-7b-2` Stage C1〜C3 時間差 Deep Standby（`EpiDeepStandby=3`＋`EpiDeepStandbyDelaySec=30`）・W-5a CB0 自動リカバリ＆Turnip 遅延ゾンビ BO キュー（`v20.0.2.209`）・`System32\drivers\Firmware\Epinephrine` 優先読込（`v20.0.2.210`）・KMD/UMD 応答性＆UWP PLM レジデンシ復帰強化（`v20.0.2.211`）・M6-3 動的 SoC/パネルプロファイル選択をすべて実機検証済み）

これまで文書ごとに散らばっていた **3 系統の呼び名**（`M0〜M5` 構想マイルストーン、`W-1〜W-7` WDDM/KMD 立ち上げラダー、`Phase 1〜5` 現行開発フェーズ）を、この 1 ファイルに統合して管理します。

---

## 1. マイルストーン統合対応表

| 現行フェーズ | 構想（`M`系） | 技術ラダー（`W`系） | 概要 | 状態 |
|---|---|---|---|---|
| **Phase 1** | `M0` / `M1` / `M2` | `W-1` 〜 `W-6b-1` | 仕様統合、表示専用 KMD、WDDM 2.x ページング/IRQ/MDP ゼロコピー Flip、PM4 IB1、3D 初描画、Turnip Vulkan 1.3 + Win32 WSI、DXVK 煙試験 | ✅ **完了** |
| **Phase 2** | `M2+` / `M3` 前半 | `W-4b(非同期)` / `W-5b` | 常時 WDDM 2.2 デスクトップ化、`epiumd_vk.dll`（`dxbc-spirv` → Turnip）、Adreno 642L 直起動の **60 Hz フル GPU DWM 合成**（`v20.0.2.182`） | ✅ **完了** |
| **Phase 3** | `M3` / `M4` 前半 | — | OS 全体での Adreno デフォルト化（`VkApps=*`）、実アプリ不具合修正（Edge / メモ帳 / Windows Terminal / UWP / SMMU Fault / `0x119`・`0x133` 根治）、ティアリング解消 | ✅ **完了** |
| **Phase 4** | `M3` 完了 / `M4` | **`W-7a / W-7b`**（電源・温間再起動） | **高速化＆安定化**（GMU 動的 DVFS・`VkPipelineCache` 永続化・W-5 GPU IRQ・60/90/120 Hz + 687 Mbps/lane DSI・`epiumd_vk.dll` サブアロケータ最適化＆PLM レジデンシ自動復帰・`v20.0.2.209`〜`v20.0.2.211` KMD ストール根治＆CB0 自動リカバリ）、**OS 全体 Vulkan 1.3 WSI/ICD**、**`vkd3d-proton v3.2`（D3D12）**、**D3D11 FL 12_0（`epid3dtest` 45/45）＋ D3D11VA VP9/H.264/HEVC Main（`epivideotest` 8/8）＋ Sparse VMA & `B2b` HW PRR（4/4）**、**`W-7a` / `W-7b-1` / `W-7b-2` 時間差 Deep Standby（`EpiDeepStandby=3` + `DelaySec=30`、22H2 & 26H2 実機検証済み）** | ✅ **実機完了** |
| **Phase 5** | **`M5`** | — | ネイティブ WDDM 2.2 D3D12 UMD（`epiumd12_vk.dll` / **FL 12_0** / `OpenAdapter12` + `dxil-spirv`）：**M5.0〜M5.4 コア＆`epid3d12demo --all` 6/6 ビット完全一致を Windows 11 22H2 & 26H2 標準 `d3d12.dll` 経由で実機全 PASS**（`D3d12Apps=` 既定空で安全な WARP 退避維持）。残件：実アプリ検証拡大・OS 既定化 | 🔧 **M5.4 実機 PASS（OS 既定化残）** |
| **Phase 6** | **`M6`（汎用化）** | — | **Akatsuki 汎用化（マルチ SoC／他 Snapdragon WoA 端末対応）**：**Phase 6-1〜6-3 完了・`spacewar` 実機検証済み**（`epi_soc_profile.hxx` / `epi_panel_profile.hxx` / `epi_profile_select.hxx` 動的プロファイル選択、`ProfileSocId=1, ProfilePanelId=1, ProfileFallback=0`、`EPI_ESCAPE_QUERY_GPU_INFO`、[PORTING_GUIDE.md](PORTING_GUIDE.md)）。残件：他 SoC 実機（SM8250/SM8350 等）での実機検証 | 🔧 **基盤・動的選択完了（他機種実機検証残）** |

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

### Phase 3：OS 全体での Adreno デフォルト化 & 実アプリ安定化（`v20.0.2.183`〜`v20.0.2.185`）
- **実アプリ／Turnip／D3D11 UMD バグ根治**：Turnip MSVC 符号付き enum ビットフィールド修正＋`SharedSystemMemorySize` ヒープ算出、`epiumd_vk.dll` モジュール化＆共有サーフェス同期（Edge / メモ帳 / Windows Terminal / タスクマネージャ / UWP すべて Adreno 正常描画、ティアリング解消）。
- **OS 全体デフォルト化（`VkApps=*`）**：`epiumd.cpp` 既定を Adreno 駆動にし、AppContainer / LPAC 権限と 512 KiB ログローテーションに対応（`ForceWarp=1` 退避スイッチ維持）。
- **カーネル安定化（`v20.0.2.184`〜`v20.0.2.185`）**：BugCheck `0x119`（VidMm 仮想ページング `PrivKey` 識別）と BugCheck `0x133`（2 ノード構成 `EPI_WDDM_NODES=2`＋ノード別プリエンプション/リセット追跡）を根治。`epid3dtest` 37/38 PASS・Edge + DWM + Taskmgr 長時間負荷で失敗/BSOD 0。

---

## 3. 進行中：Phase 4（高速化・`vkd3d-proton`・`W-7` 電源・開発環境）

1. **高速化・レスポンス改善（Phase 4-1・`v20.0.2.186`〜`v20.0.2.187` ✅ 完了・実機検証済み）**
   - **GMU 動的 DVFS（315 ↔ 450 / 550 MHz）**：検証済み SM7325 OPP（`315 / 450 / 550 MHz`）を HFI `PERF_TABLE` に展開し、描画時に自動ブースト・300 ms アイドルで 315 MHz へ自動降圧（`EpiGpuPerfLevel` でライブ切替・退避可）。実機 58 回切替・失敗 0、`epid3dtest` GPU 合計時間 **`33.40 ms（315 MHz）→ 21.58 ms（450 MHz）→ 20.23 ms（550 MHz、1.65×）`**。
   - **KMD W-5 ハードウェア GPU IRQ 起床（`v20.0.2.187`）**：300 µs 超のフレーム待ちを `CACHE_FLUSH_TS` IRQ（`0x80000004`）→ ISR → DPC → `KEVENT` 起床へ刷新し、15.625 ms タイマー丸めと CPU スピンを同時解消（16〜40 ms 帯のフレームを **43.0% → 0.7%** へ削減、99.3% が 12 ms 未満・中央値 ~2 ms）。
   - **`epiumd_vk.dll` 3 スロット非同期パイプライン化**：3 フレーム並列コマンドバッファ／フェンス／リング／遅延解放に刷新し、`VkFlush` やリング/ディスクリプタ折り返し時の CPU ストールを解消。
   - **静音ログ & 高速起動**：`LogLevel=0` 既定（エラー/フォールバック/遅延のみ記録）、初回プローブの軽量化（4 KiB）と `CreateDevice` 重複セルフテスト省略。
   - **Chrome / Electron 動作軽量化（`epiumd_vk.dll`、2026-12-29 ✅ 完了・実機検証済み）**：`EpiVkSubAllocator`（サブアロケーション）・`FirstSlices`・非同期プライベート `VkFlush`・16 MiB/slot アップロードリングを実装し、型付きカラーイメージの `MUTABLE_FORMAT` 復元・短ストライド動的頂点ガード・共有サーフェストレイラー順序保証・非コヒーレントホスト退避ガード・ホスト単体テスト **21,303/21,303 PASS** を達成。実機 `epid3dtest` は **45/45 PASS を 720 ms**（ベースライン 1,930 ms 比 **2.68×**、`many_objects` **16 ms = 27.4×**、GPU Fault 0）で完走。
   - **サインイン直後の一時 UI 引っかかり対策**：`VkPipelineCache` ディスク永続化を投入済み。マルチプロセス同時 GPU Submit 時の待ち時間最適化は継続追跡。
2. **Vulkan WSI & ICD 本整備（Milestone A1・2026-12-29 ✅ 完了・実機検証済み）**
   - `C:\Windows\System32\vulkan_freedreno.dll` + `epinephrine_icd.arm64.json` + AppContainer/LPAC ACL + `HKLM\SOFTWARE\Khronos\Vulkan\Drivers` + `Class\0001\VulkanDriverName` を常設（[src/turnip/install_vulkan_icd.ps1](../src/turnip/install_vulkan_icd.ps1)）。
   - `tu_device.cc` にアダプタ LUID 公開（`deviceLUIDValid=1`）、`wsi_common_win32.cpp` の GDI DC リーク修正・リサイズ `OUT_OF_DATE` 検知・ARM64 NEON Write-Combined 高速ブリット・3 Present モード（`FIFO` / `IMMEDIATE` / `MAILBOX`）を実装。環境変数ゼロの `epivkprobe --wsi-test` で **`FIFO` 58.6 FPS / `IMMEDIATE` 331.4 FPS / `MAILBOX` 329.2 FPS・10 回リサイズ OK・GDI ハンドル増分 0** を実機達成。
3. **`vkd3d-proton v3.2`（Direct3D 12 → Vulkan・Milestone A2・2026-12-29 ✅ 完了・実機検証済み）**
   - 無改変 `vkd3d-proton v3.2`（`16ff748bd71a866`）を `llvm-mingw` で Windows ARM64 向けにビルド（[src/vkd3d/README.md](../src/vkd3d/README.md)、inbox DLL 依存のみ）。
   - 実機 Adreno 642L 上の `epid3d12demo.exe`（`dxc` SM 6.0 DXIL）で **`MaxSupportedFL=11_1`, `HighestShaderModel=6.0`, `WaveOps=1 [64..128]`, `Int64ShaderOps=1`**、Clear＋RGB 三角形 **`maxErr=(0,0,0)` `bgRows=512/512`**、`cs_6_0` Compute **1024/1024 dwords 完全一致**、および DXVK `dxgi.dll` 併用 640×640 `FLIP_DISCARD` ウィンドウ表示 **30/30 フレーム（116.1 FPS）** を実機達成。
4. **`W-7`：電源管理・温間再起動・スリープ復帰**（[platform/MANIFEST.md](../platform/MANIFEST.md)）
   - **`W-7a`：GPU 温間再起動・TDR 復帰（`v20.0.2.189` ✅ 完了・実機検証済み・PEP0 不要）**
     - SM7325 の PEP0 は表示系（MDSS/DSI）のみで、GPU コア電源（`GPU_CC` / `RSCC`）はドライバ直接制御。
     - `p->rscc`（起床マイクロコード `0x180..0x184` + `STATUS0` bit24 マスク付きリードバック）と `p->setup`（`GMU_RPMH_CTRL=0xF11`）適用直後に **`a6xx_rpmh_start`**（`RSCC_CONTROL_REQ=bit1` → `ACK bit1` → `SEQ_BUSY=0` → `REQ=0`）を実行し、実機の PDC sleep 状態（`0x00010006, SEQ_BUSY=1, ACK=1`）から `0x01000000` へクリーン起床することを確認。
     - TZ 認証済み ZAP（`ZapOnce\ZapAuthenticated=1`）は PAS SMC を重複発行せず `EPI_ZAP_STEP_WARM_REUSED (0x14FF)` で再利用し、毎回 `CP_SET_SECURE_MODE(0)` + 16×16 塗りつぶし検証を実行（未認証クレイムは fail-closed）。
     - 揮発性 `BootState` に `GpuWarmStarts` / `GpuWarmFails`（上限 2）/ `GpuQuarantined`（ブート単位隔離）を実装し、`EpiResetAdapter` / `EpiWddmRestartFromTimeout`（TDR 復帰）と Admin 限定 `EPI_ESCAPE_WARM_RESTART`（ライブ温間再起動）を実装。実機で **3 回連続ライブ温間 GMU 再起動（各 ~2.7 s、失敗 0）** 後に `epid3dtest` 37/38 PASS・`epiprobe --d3d11-gpu` PASS・DVFS 550 MHz 稼働を確認。
     - 備考：稼働中 POST ディスプレイドライバへの強制 PnP 置換（`UpdateDriverForPlugAndPlayDevicesW`）は DWM / `dxgmms2` 側の `0x10E (0xB, STATUS_INSUFFICIENT_RESOURCES)` を誘発し得るため、ドライバ置換自体は再起動またはオフスクリーン診断導入後に別途整理。
     - **診断描画のオフスクリーン化（`v20.0.2.190` ✅ 完了・実機検証済み）**：`EpiGpuOffscreenDiag`（永続 WDDM 既定 `1`）有効時は IOVA `0x71000000`（`0x120000` B）を UEFI FB ではなく非キャッシュ RAM へ割り当て、`D-1`〜`B-1` と `P-2 SelfTest` をすべてオフスクリーン描画＆検証（可視画面 `0xE1000000` への書き込み 0、起動時／温間再起動時の画面チラつき解消、温間再起動時間を **~2.74 s → ~1.72 s（約 1 秒短縮）** へ改善）。
   - **`W-7b`：表示系 D3 消灯→D0 復帰・PEP0 / PoFx 連携**
     - **`W-7b-1`：OLED パネル完全消灯・復帰 & アダプタ D3/D0 温間 GPU 復帰（`v20.0.2.191` ✅ 完了・実機検証済み）**：`epi_dsi.cxx` の DSI0 CMD DMA に DCS ショートライト（`0x05`）を追加し、Monitor D3 で Visionox RM692E5 `<DSITermSequence>`（`0x28 DISPLAY_OFF` → `0x10 SLEEP_IN`）による真の 0 nit OLED 消灯、Monitor D0 で `0x11 SLEEP_OUT` → 輝度復元（`0x51`）→ `0x29 DISPLAY_ON` を実装（`Device Parameters\EpiPanelPower` 既定 `1`）。Adapter D3/D0 には `EpiSuspendLiveGpu` / `EpiResumeLiveGpu`（W-7a オフスクリーン温間再起動）を接続し、実機で 3 回連続の画面消灯→物理電源ボタン復帰（`PanelPowerOffs=3 / PanelPowerOns=3 / PanelPowerFails=0`、`DsiCtrlOnWake=0x1F5`、輝度復元・60 Hz VSync・復帰後 `epid3dtest` 37/38 PASS・FT3680 222〜227 ms 復帰）を確認。
     - **`W-7b-2`：PEP0 / PoFx F1（`disp_cc_mdss_core_gdsc` 完全遮断）→ フル再初期化＆時間差 Deep Standby（`v20.0.2.208` ✅ Stage C1〜C3 実機検証済み）**：`C0` として FOD 向け `EPI_ESCAPE_PANEL_HBM`（`Op=3`・Admin/SYSTEM 権限限定・10 秒安全ウォッチドッグ＋D3 強制消灯）を統合。6 コンポーネント PoFx 登録（`G0MD` / `G4MD` / `G5MD`・`epi_pofx.hxx`）、`KMUTEX` 化、`GmuGxSlumber` の GBIF HALT 制御修正、`VidMem` の `PreservedDuringStandby=TRUE` / `PreservedDuringHibernate=TRUE`、G0MD F0 完了後の W-4b 自動再有効化、PRR 4 KiB ページ永続化＆ASID 1/2 両方 TLB 無効化、WDDM ウォーム再起動時の残留 `CB0_FSR`/`CB1_FSR`/`sGFSR` W1C クリア、および **時間差 Deep Standby（`EpiDeepStandbyDelaySec`・`0..3600` 秒、短時間消灯時は即復帰・設定秒数経過後に GDSC 遮断）** を実装（`mdss_cold_test` 1,881×2・`smmu_test`・`w4b_wake_test` 全 PASS）。あわせて `epiumd_vk.dll` / `epiumd12_vk.dll` / Turnip `vulkan_freedreno.dll` の `MapGpuVa` / `MakeResident` `PagingFenceValue` 引数評価順・同期待ちバグも根治。実機 `v20.0.2.208`（`EpiDeepStandby=3`, `DelaySec=30`）で 10 秒即復帰（`DelayCancelled=1`）＋ 45 秒時間差 Deep Standby（`DelayFired=1, Collapses=1, Wakes=1, WakeFails=0, LastStep=7, PofxWakeW4bPrecond=0`、`WddmFlipMdp` 1,097/1,097、復帰後 `GpuWddmRender` 301/301・通算 `WddmRenderGpu` **1,671/1,671・失敗 0・PagingFails 0**）を達成。
   - **60 / 90 / 120 Hz リフレッシュレート切り替え＋DSI リンク高速化（`v20.0.2.194` ✅ 完了・実機検証済み）**：RM692E5 の DCS（`FE 40` → `BD 00/06/07` → `FE 00`）、EDID の DTD、VidPn の 3 モード、消灯復帰時の再送を実装（`Device Parameters\EpiDynamicRefresh` 既定 `1`）。UEFI が残す DSI リンクは 343.5 Mbps/lane（実測 15.17 ms/frame）で 90 / 120 Hz に間に合わないため、PLL の出力分周を 1/2 → 1/1 にして 687 Mbps/lane へ上げる `EpiDsiBoost`（既定 `0`＝読み取りのみ、`1`＝1 回だけ、`2`＝毎回、失敗時は自動ロールバック）を追加。実機で `MdpClkKhz=379,999`、`DsiLinkKhz=687,001`、実測フレーム転送 **`7,598 µs`**（理論値 7,602 µs）、`RefreshMask=7`（60/90/120 Hz）、**`ActiveRefreshHz=120`**、`TeSyncConfig=0x00180042`（分周 66）、電源ボタン消灯/復帰（`PanelPowerOffs/Ons=2/2`, `PanelPowerFails=0`, `VsyncSkipped=0`, `RefreshFails=0`）を確認し、`EpiDsiBoost=2` 永続運用へ移行済み。
5. **GPU メモリ拡張・Sparse VMA・D3D11 FL 12_0 & D3D11VA フル対応（✅ 完了・22H2/26H2 実機検証済み）**
   - **GPU Aperture 2 GB 拡張 & 単一アロケーション上限撤廃（`v20.0.2.192` ✅ 完了・実機検証済み）**：`EPI_WDDM::Aperture` を動的プール確保（2 GB / 524,288 ページ → 1 GB → 256 MB フォールバック、`BaseAddress=0x80000000`）へ移行し、`EpiWddmCreateAllocation` で Aperture ターゲット確保の上限を `W->VidMemSize`（128 MB）から `W->ApertureSize`（2 GB）へ解放。実機 Adreno 642L で **単一 512 MB GPU バッファの全面 GPU 書き込み/読み戻し**と **同時 1152 MB（> 1 GB）ライブ確保＋3×256 MB `CopyResource` チェーン**をビット完全一致（`WddmApertureMb=2048` / `WddmPagingErrorMask=0`）で検証済み。
   - **Turnip Sparse VMA + KMD Sparse GpuMmu + `B2b` HW PRR（`v20.0.2.206` ✅ 完了・実機検証済み）**：KMD `DXGK_GPUMMUCAPS` に `ZeroInPteSupported=1` / `ReadOnlyMemorySupported=1` を公開し、Adreno SMMU-500 の HW PRR プローブ＆有効化（`epi_prr_probe.hxx`、ウォーム再起動跨ぎの永続 PRR ページ PA 保持）を実装。実機で **`GpuPrrSupported=1`, `GpuPrrTzLocked=0`, `GpuPrrRbActlr=0x23`**、Turnip `prr=1`、`epivkprobe --sparse-test` および `--sparse-prr-test` **4/4 PASS**（`sparseBinding=1`, `sparseResidency*`, `bufferDeviceAddressCaptureReplay=1`、`bad=0`）を達成。
   - **D3D11 FL 12_0 昇格 & SoC 非依存 D3D11VA ハードウェアデコード／VideoProcessor（`v20.0.2.209`〜`v20.0.2.211` ✅ 完了・22H2/26H2 実機検証済み）**：`epiumd_vk.dll`（および `epiumd12_vk.dll`）を真正 **Feature Level 12_0** へ引き上げ、`epid3dtest` **45/45 PASS** を維持。さらに SoC 非依存の NV12・`ID3D11VideoProcessor`・D3D11VA（VP9 / H.264 / HEVC Main VPS/SPS/PPS + RPS インライナ）を実装し、`epivideotest` **8/8 PASS** を達成。
   - **`v20.0.2.209`〜`v20.0.2.211` KMD/UMD 安定化＆26H2（`26300.10253`）実機検証（✅ 完了）**：
     - `v20.0.2.209`：KMD W-5a CB0 自動リカバリ＋Turnip 遅延ゾンビ BO キュー（`turnip_zombie_test` PASS）。
     - `v20.0.2.210`：ファームウェア読込先を `C:\Windows\System32\drivers\Firmware\Epinephrine` 優先（旧 `C:\Epinephrine\fw\` フォールバック付き）へ変更。
     - `v20.0.2.211`：KMD の W-5a アクティブ時 Node 0 冗長 W-3b-2 フェンス省略（`EpiW5HasOpened`）、揮発性 `EpiDiag` への `ZwFlushKey` 削除＋定常監視 5 秒化＆初回のみ FB サンプリング（`EpiFrameDiag=1`/`EpiDiagLive=1` で切替可）、GMU 定期診断（250 ms/30 s）＆DVFS アイドル降圧（1500 ms）調整、および `epiumd_vk.dll` の `VkDxgiOfferResources`/`VkDxgiReclaimResources`/`VkDxgiTrimResidencySet`＋`EnsureKmdSurfacesResident`（UWP PLM サスペンド／DXGI Trim 後の KMD レジデンシ自動復帰）を実装。Windows 11 ARM64 26H2（`26300.10253`）実機で `epivkprobe --sparse-prr-test` **4/4**、`epid3dtest` **45/45**、`epid3d12demo --all` **6/6 ビット完全一致**、`epivideotest` **8/8**、`EpiDeepStandby=3` + `DelaySec=30` を全件確認済み。

---

## 5. 進行中（M5.4 実機 PASS）：Phase 5 / `M5`（ネイティブ WDDM 2.2 D3D12 UMD）

- **`M5.0`〜`M5.4` 実機 PASS（2026-12-29 / 2027-01-01 FL 12_0 & 26H2 検証済み ✅）**：
  - `vkd3d-proton` の **`dxil-spirv`** を `clang-cl /MT` 静的リンク（LLVM 不要、`KERNEL32.dll` 単独インポート）したネイティブ WDDM 2.2 D3D12 UMD（[src/epinephrine/umd12_vk/](../src/epinephrine/umd12_vk/README.md) `epiumd12_vk.dll`、Feature Level **12_0**）と `epiumd.dll!OpenAdapter12` ルータを実装。
  - `C:\ProgramData\Epinephrine\umd.cfg` の `[umd] D3d12Apps=`（既定空＝非対象プロセスは安全に WARP フォールバック）＋ `ForceWarp=1` 強制退避を維持。
  - **`vkd3d-proton` ゼロ・Windows 11 22H2 & 26H2 (`26300.10253`) 標準 `C:\Windows\System32\d3d12.dll` + `d3d12core.dll` + `dxgi.dll` 経由**の実機 `epid3d12demo.exe --all` で **`Epinephrine Adreno 642L`**（DDI `0022`, FL `12_0`, SM `6.0`, `WaveOps=1 [64..128]`, `Int64ShaderOps=1`）が起動し、**6/6 ビット完全一致 PASS（`lost=0`）** を実機達成。
- **残件**：実アプリ（DirectML / Dawn WebGPU / WinUI 等）の互換検証拡大と OS 既定化。

---

## 6. 進行中（Phase 6-1〜6-3 `spacewar` 実機完了）：Phase 6 / `M6`（Akatsuki 汎用化 — 他 Snapdragon / Adreno WoA 端末への横展開）

[docs/ARCHITECTURE.md](ARCHITECTURE.md) §4 および [docs/PORTING_GUIDE.md](PORTING_GUIDE.md) の整理に基づき、SM7325 / Adreno 642L 固有部の切り出し・動的ハンドシェイク・動的プロファイル選択を **`v20.0.2.206` で実機完了**：

1. **SoC / GPU プロファイル分離（Phase 6-1 & 6-2 ✅ 実機完了）**：`epi_soc_profile.hxx`（SM7325 実機プロファイル＋SM8250/A650・SM8350/A660・SM8450/A730・SM8550/A740 参照プロファイル）を導入し、`epi_gmu.cxx` / `epi_gpu.cxx` / `epi_smmu.cxx` / `epi_zap.cxx` / `gmu/hfi.inc` / `wddm/adapter.inc` をプロファイル駆動化。
2. **KMD → Turnip 動的ハンドシェイク（Phase 6-1 ✅ 実機完了）**：読み取り専用 Escape `EPI_ESCAPE_QUERY_GPU_INFO`（`Op=4`、128 B 固定 ABI、AppContainer/LPAC 許可）を実装し、`tu_knl_epinephrine.cc` の `0x06030500` ハードコードを撤廃。実機で `chip_id=0x06030500 gpu_id=635 gmem=512KB` 動的取得を確認済み。
3. **ディスプレイ・パネル抽象化＆動的プロファイル選択（Phase 6-2 & 6-3 ✅ `spacewar` 実機完了）**：`epi_panel_profile.hxx`（RM692E5＋汎用 UEFI GOP フォールバック）と `epi_profile_select.hxx` による動的選択を導入し、実機テレメトリ **`ProfileSocId=1, ProfilePanelId=1, ProfileFallback=0`** を確認済み（[docs/PORTING_GUIDE.md](PORTING_GUIDE.md) 整備済み）。
4. **残件**：他 Snapdragon（Adreno 6xx / 7xx / 8xx）WoA 実機での持ち込み検証。
