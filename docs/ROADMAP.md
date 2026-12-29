# Akatsuki / Epinephrine ロードマップ & マイルストーン正本

最終更新：2026-12-29（基準：`v20.0.2.198` — A1 OS 全体 Vulkan 1.3 ICD/WSI・A2 `vkd3d-proton v3.2` D3D12・B1 D3D11 FL 11_1 44/44 FULL PASS・B2a Turnip Sparse VMA + KMD Sparse GpuMmu・M5.0〜M5.3 ネイティブ Windows 11 標準 `d3d12.dll` (`epiumd12_vk.dll` + `dxil-spirv`)・M6-1/6-2 マルチ SoC/パネルプロファイル化＆動的 `EPI_ESCAPE_QUERY_GPU_INFO` ハンドシェイクをすべて実機 Adreno 642L で検証済み）

これまで文書ごとに散らばっていた **3 系統の呼び名**（`M0〜M5` 構想マイルストーン、`W-1〜W-7` WDDM/KMD 立ち上げラダー、`Phase 1〜5` 現行開発フェーズ）を、この 1 ファイルに統合して管理します。

---

## 1. マイルストーン統合対応表

| 現行フェーズ | 構想（`M`系） | 技術ラダー（`W`系） | 概要 | 状態 |
|---|---|---|---|---|
| **Phase 1** | `M0` / `M1` / `M2` | `W-1` 〜 `W-6b-1` | 仕様統合、表示専用 KMD、WDDM 2.x ページング/IRQ/MDP ゼロコピー Flip、PM4 IB1、3D 初描画、Turnip Vulkan 1.3 + Win32 WSI、DXVK 煙試験 | ✅ **完了** |
| **Phase 2** | `M2+` / `M3` 前半 | `W-4b(非同期)` / `W-5b` | 常時 WDDM 2.2 デスクトップ化、`epiumd_vk.dll`（`dxbc-spirv` → Turnip）、Adreno 642L 直起動の **60 Hz フル GPU DWM 合成**（`v20.0.2.182`） | ✅ **完了** |
| **Phase 3** | `M3` / `M4` 前半 | — | OS 全体での Adreno デフォルト化（`VkApps=*`）、実アプリ不具合修正（Edge / メモ帳 / Windows Terminal / UWP / SMMU Fault / `0x119`・`0x133` 根治）、ティアリング解消 | ✅ **完了** |
| **Phase 4** | `M3` 完了 / `M4` | **`W-7a / W-7b`**（電源・温間再起動） | **高速化**（GMU 動的 DVFS・`VkPipelineCache` 永続化・W-5 GPU IRQ・60/90/120 Hz + 687 Mbps/lane DSI）、**OS 全体 Vulkan 1.3 WSI/ICD**、**`vkd3d-proton v3.2`（D3D12）**、**D3D11 FL 11_1（44/44）＋ Sparse VMA**、**`W-7a` / `W-7b-1`**、残件：**`W-7b-2`（PEP0/PoFx MDSS GDSC 遮断）**・`B2b` HW PRR | 🔧 **ほぼ完了（残 `W-7b-2` C1〜C3）** |
| **Phase 5** | **`M5`** | — | ネイティブ WDDM 2.2 D3D12 UMD（`epiumd12_vk.dll` / `OpenAdapter12` + `dxil-spirv`）：**M5.0〜M5.3 コアを Windows 11 標準 `d3d12.dll` 経由で実機全 PASS**（`D3d12Apps=` オプトイン保護付き）。残件：M5.4 実アプリ／SwapChain 拡大・OS 既定化 | 🔧 **コア実機 PASS（M5.4 残）** |
| **Phase 6** | **`M6`（汎用化）** | — | **Akatsuki 汎用化（マルチ SoC／他 Snapdragon WoA 端末対応）**：**Phase 6-1 & 6-2 完了・実機検証済み**（`epi_soc_profile.hxx` / `epi_panel_profile.hxx` による KMD プロファイル駆動＋動的 `EPI_ESCAPE_QUERY_GPU_INFO` Turnip ハンドシェイク）。残件：他 SoC 実機（SM8250/SM8350 等）への移植検証 | 🔧 **基盤実機完了（他機種検証残）** |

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
   - **今後の追加改善メモ（サインイン直後の一時 UI 引っかかり対策）**：起動・サインイン直後に `MsMpEng` / `StartMenuExperienceHost` / `SearchHost` / `TabTip` 等が一斉起動する間、設定アプリ（WinUI/XAML）の一時フリーズやデスクトップの青い選択枠（DWM 合成レイヤ）が一時的に出ず、落ち着くと正常化する事象を観測（TDR / SMMU Fault / `DEVICE_LOST` / WARP 落ちはいずれも 0）。`umd_vk.log` 上では `dwm.exe [vk] SlowPipeline`（228 ms、初回 Turnip シェーダコンパイル）および `dwm.exe`（103 ms）と `Explorer.EXE`（92 ms）の同一時刻 `SlowSubmit` が記録されている。対策候補：① **`epiumd_vk.dll` への `VkPipelineCache` ディスク永続化**（再起動ごとの初回シェーダ再コンパイル回避）、② **マルチプロセス同時 GPU Submit 時の単一リング競合・待ち時間解析**、③ リフレッシュレート切替/消灯直後の `dwm.exe Present -> 0x80070057`（1 フレーム）の確認。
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
     - **`W-7b-2`：PEP0 / PoFx F1（`disp_cc_mdss_core_gdsc` 完全遮断）→ フル再初期化（基盤 `v20.0.2.198` 投入済み・実機 C1〜C3 残）**：`C0` として FOD 向け `EPI_ESCAPE_PANEL_HBM`（`Op=3`・Admin/SYSTEM 権限限定・10 秒安全ウォッチドッグ＋D3 強制消灯）を `v20.0.2.198` へ統合済み。あわせて MDSS/DPU 7.2/DSC/DSI PHY ゴールデンスナップショット＋原子 MMIO ガード（`epi_mdss_snap.hxx`）と RM692E5 実 XML 106 コマンド完全コールド初期化（`epi_dsi_cold.hxx`、ホスト単体テスト **1,530/1,530 PASS**）を整備済み。次段階で `\_SB.PEP0`（`G0MD` / `G4MD` / `G5MD`）PoFx F1 登録と実機 GDSC 遮断→コールド復帰（C1〜C3）を段階検証する。
   - **60 / 90 / 120 Hz リフレッシュレート切り替え＋DSI リンク高速化（`v20.0.2.194` ✅ 完了・実機検証済み）**：RM692E5 の DCS（`FE 40` → `BD 00/06/07` → `FE 00`）、EDID の DTD、VidPn の 3 モード、消灯復帰時の再送を実装（`Device Parameters\EpiDynamicRefresh` 既定 `1`）。UEFI が残す DSI リンクは 343.5 Mbps/lane（実測 15.17 ms/frame）で 90 / 120 Hz に間に合わないため、PLL の出力分周を 1/2 → 1/1 にして 687 Mbps/lane へ上げる `EpiDsiBoost`（既定 `0`＝読み取りのみ、`1`＝1 回だけ、`2`＝毎回、失敗時は自動ロールバック）を追加。実機で `MdpClkKhz=379,999`、`DsiLinkKhz=687,001`、実測フレーム転送 **`7,598 µs`**（理論値 7,602 µs）、`RefreshMask=7`（60/90/120 Hz）、**`ActiveRefreshHz=120`**、`TeSyncConfig=0x00180042`（分周 66）、電源ボタン消灯/復帰（`PanelPowerOffs/Ons=2/2`, `PanelPowerFails=0`, `VsyncSkipped=0`, `RefreshFails=0`）を確認し、`EpiDsiBoost=2` 永続運用へ移行済み。
5. **GPU メモリ拡張・Sparse VMA & D3D11 FL 11_1 フル対応（✅ 完了・実機検証済み）**
   - **GPU Aperture 2 GB 拡張 & 単一アロケーション上限撤廃（`v20.0.2.192` ✅ 完了・実機検証済み）**：`EPI_WDDM::Aperture` を動的プール確保（2 GB / 524,288 ページ → 1 GB → 256 MB フォールバック、`BaseAddress=0x80000000`）へ移行し、`EpiWddmCreateAllocation` で Aperture ターゲット確保の上限を `W->VidMemSize`（128 MB）から `W->ApertureSize`（2 GB）へ解放。実機 Adreno 642L で **単一 512 MB GPU バッファの全面 GPU 書き込み/読み戻し**と **同時 1152 MB（> 1 GB）ライブ確保＋3×256 MB `CopyResource` チェーン**をビット完全一致（`WddmApertureMb=2048` / `WddmPagingErrorMask=0`）で検証済み。
   - **Turnip Sparse VMA + KMD Sparse GpuMmu（Milestone B2a・`v20.0.2.198` ✅ 完了・実機検証済み）**：KMD `DXGK_GPUMMUCAPS` に `ZeroInPteSupported=1` / `ReadOnlyMemorySupported=1` を公開し、`EpiPteToDesc` の Zero PTE 変換と `sparse_test.cxx` を整備。Turnip `tu_knl_epinephrine.cc` に `D3DKMTReserveGpuVirtualAddress` / `D3DKMTUpdateGpuVirtualAddress` を実装し、実機 `epivkprobe --sparse-test` で **`sparseBinding=1`, `bufferDeviceAddressCaptureReplay=1`**、256 KiB スパースバッファ／64 KiB タイル動的バインド→GPU 塗りつぶし→リマップ→アンバインド→TLB フラッシュの全段ビット完全一致（`bad=0`）を達成（残件：`B2b` HW PRR 調査による `sparseResidency*` 拡張）。
   - **D3D11 FL 11_1 フル準拠（Milestone B1・`epid3dtest` 44/44 FULL PASS ✅ 完了・実機検証済み）**：`epiumd_vk.dll` で `D3D11_1DDI_3DPIPELINELEVEL_11_1` を有効化し、`VK_EXT_multisampled_render_to_single_sampled` による Target-Independent Rasterization（`ForcedSampleCount=4` + 1× RTV）、64 UAV スロット（VS+PS）、CB オフセット＆部分更新、LogicOp、`ClearView` を実装。実機 Adreno 642L で **`feature level B.1` / `44 passed, 0 failed`** を達成。

---

## 5. 進行中（コア実機 PASS）：Phase 5 / `M5`（ネイティブ WDDM 2.2 D3D12 UMD）

- **`M5.0`〜`M5.3` コア実機 PASS（2026-12-29 / `v20.0.2.198` ✅）**：
  - `vkd3d-proton` の **`dxil-spirv`** を `clang-cl /MT` 静的リンク（LLVM 不要、`KERNEL32.dll` 単独インポート）したネイティブ WDDM 2.2 D3D12 UMD（[src/epinephrine/umd12_vk/](../src/epinephrine/umd12_vk/README.md) `epiumd12_vk.dll`）と `epiumd.dll!OpenAdapter12` ルータを実装。
  - `C:\ProgramData\Epinephrine\umd.cfg` の `[umd] D3d12Apps=`（既定空＝非対象プロセスは安全に WARP フォールバック）＋ `ForceWarp=1` 強制退避を実装。
  - **`vkd3d-proton` ゼロ・Windows 11 標準 `C:\Windows\System32\d3d12.dll` + `d3d12core.dll` + `dxgi.dll` 経由**の実機 `epid3d12demo.exe` で **`Epinephrine Adreno 642L`（DDI `0022`, FL `11_0`, SM `6.0`, `WaveOps=1 [64..128]`, `Int64ShaderOps=1`）** が起動し、`device` / `clear_and_triangle`（**`maxErr=(0,0,0)` `alphaErr=0` `bgRows=512/512`**）/ `compute_cs6`（**`1024/1024` dwords 完全一致**）の **全 3 テスト PASS（`lost=0`）** を実機達成。
- **残件（`M5.4`）**：`DXGI` SwapChain ウィンドウ表示、`ExecuteIndirect` / クエリ / バインドレス拡張、FL `12_0` 昇格、実アプリ（DirectML / Dawn WebGPU / WinUI 等）検証と OS 既定化。

---

## 6. 進行中（基盤実機完了）：Phase 6 / `M6`（Akatsuki 汎用化 — 他 Snapdragon / Adreno WoA 端末への横展開）

[docs/ARCHITECTURE.md](ARCHITECTURE.md) §4 の整理に基づき、すでに汎用的な約 7 割（`epiumd_vk.dll`・`epiumd12_vk.dll`・Mesa Turnip・`tu_knl_epinephrine.cc`・WDDM 2.2 KMD 枠組み）を活かしつつ、SM7325 / Adreno 642L 固有部の切り出しと動的ハンドシェイクを **`v20.0.2.198` で完了・実機検証**：

1. **SoC / GPU プロファイル分離（Phase 6-1 & 6-2 ✅ 実機完了）**：`epi_soc_profile.hxx`（SM7325 実機プロファイル＋SM8250/A650・SM8350/A660・SM8450/A730・SM8550/A740 参照プロファイル）を導入し、`epi_gmu.cxx` / `epi_gpu.cxx` / `epi_smmu.cxx` / `epi_zap.cxx` / `gmu/hfi.inc` / `wddm/adapter.inc` をプロファイル駆動化（`profile_test.cxx` 265/265 PASS、`spacewar` 100% 等価動作をコールドブート検証済み）。
2. **KMD → Turnip 動的ハンドシェイク（Phase 6-1 ✅ 実機完了）**：読み取り専用 Escape `EPI_ESCAPE_QUERY_GPU_INFO`（`Op=4`、128 B 固定 ABI、AppContainer/LPAC 許可）を実装し、`tu_knl_epinephrine.cc` の `0x06030500` ハードコードを撤廃。実機で `TU: info: epinephrine: KMD GPU info chip_id=0x06030500 gpu_id=635 gmem=512KB` 動的取得を確認済み。
3. **ディスプレイ・パネル抽象化（Phase 6-1 & 6-2 ✅ 実機完了）**：`epi_panel_profile.hxx` に `g_EpiPanelSpacewarRm692e5` と新規機種向け安全フォールバック `g_EpiPanelGenericGop`（UEFI GOP＋MDP `VIG0`、パネル固有 DCS 送信なし）を分離し、`epi_dsi.cxx` / `wddm/adapter.inc` をプロファイル駆動化。
4. **残件（Phase 6-3）**：ACPI `_DSD` / 複数ハードウェア ID による単一バイナリ動的プロファイル選択と、他 Snapdragon（SM8250 / SM8350 等）WoA 実機での持ち込み検証。
