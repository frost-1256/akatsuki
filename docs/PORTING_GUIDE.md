# Akatsuki / Epinephrine 新規 Snapdragon WoA 端末 移植ガイド (Porting Guide)

対象：Qualcomm Adreno 6xx / 7xx / 8xx を搭載した Windows on ARM (WoA) スマートフォン・ノート PC へ、単一バイナリの **Epinephrine.sys** + **epiumd / epiumd_vk / epiumd12_vk** + **Mesa Turnip (`vulkan_freedreno.dll`)** スタックを持ち込む手順書（Milestone M6 Phase 6-3）。

> [!IMPORTANT]
> 現在 **実機検証済み（`ReferenceOnly = 0`）** なのは **Nothing Phone (1) `"spacewar"`（SM7325 / Adreno 642L / `ACPI\AKAT0001`）** のみです。
> その他の SoC プロファイル（SM8150 / SM8250 / SM8350 / SC8280XP / SM8450 / SM8550 / SM8650 / X1E80100 / SM8750）は Linux mainline (`a6xx_catalog.c` / `a8xx_catalog.c` / `arch/arm64/boot/dts/qcom/*.dtsi`) および Mesa Freedreno (`freedreno_devices.py`) に基づく **参照プロファイル（`ReferenceOnly = 1`, `[UNVERIFIED ON LIVE HW]`）** です。実機持ち込み時は必ず 1 ステップずつ検証してください。

---

## 1. 組み込み SoC プロファイル & ACPI ハードウェア ID 一覧

`src/epinephrine/epi_soc_profile.hxx` と `src/epinephrine/Sample/Epinephrine.inf` は、以下の 10 SoC に対応しています。

| 世代 | SoC | GPU | `SocId` | ACPI `_HID` (INF) | `ChipId` (`GpuId`) | GMEM / CCU / VA / HBB | 状態 |
|---|---|---|---|---|---|---|---|
| **Adreno 6xx** | `SM7325` | Adreno 642L (A635) | `1` | `ACPI\AKAT0001` (`SUBSYS_IDP07325`) | `0x06030500` (`635`) | 512 KiB / 2 / 36-bit / 14 | ✅ **実機検証済み (`spacewar`)** |
| **Adreno 6xx** | `SM8150` | Adreno 640 | `6` | `ACPI\AKAT8150` | `0x06040001` (`640`) | 1024 KiB / 2 / 36-bit / 15 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 6xx** | `SM8250` | Adreno 650 | `2` | `ACPI\AKAT8250` | `0x06050002` (`650`) | 1152 KiB / 3 / 36-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 6xx** | `SM8350` | Adreno 660 | `3` | `ACPI\AKAT8350` | `0x06060001` (`660`) | 1536 KiB / 3 / 36-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 6xx** | `SC8280XP` | Adreno 690 (8cx Gen 3) | `7` | `ACPI\AKAT8280` | `0x06090000` (`690`) | 4 MiB / 8 / 36-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 7xx** | `SM8450` | Adreno 730 | `4` | `ACPI\AKAT8450` | `0x07030001` (`730`) | 2 MiB / 4 / 48-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 7xx** | `SM8550` | Adreno 740 | `5` | `ACPI\AKAT8550` | `0x43050A01` (`740`) | 3 MiB / 6 / 48-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 7xx** | `SM8650` | Adreno 750 (8 Gen 3) | `8` | `ACPI\AKAT8650` | `0x43051401` (`750`) | 3 MiB / 6 / 48-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 7xx** | `X1E80100` | Adreno X1-85 (X Elite) | `9` | `ACPI\AKAT0X1E` | `0x43050C01` (`740`) | 3 MiB / 6 / 48-bit / 16 | 🧪 参照 `[UNVERIFIED ON LIVE HW]` |
| **Adreno 8xx** | `SM8750` | Adreno 830 (Gen 8) | `10` | `ACPI\AKAT8750` | `0x44050001` (`830`) | 12 MiB / 6 / 48-bit / 16 | 🧪 Gen 8 参照 `[UNVERIFIED ON LIVE HW]` |

> [!NOTE]
> - `SM8150` は他世代と異なり GPU/GMU/GPU_CC/SMMU のベースアドレスが **`0x02C00000` 帯**（`GPU=0x02C00000`, `GMU=0x02C6A000`, `GPU_CC=0x02C90000`, `SMMU=0x02CA0000`）です。
> - `SM8750`（Adreno 830 / Gen 8）は 3 スライス構成と新非コンテキスト空間を持ち、カーネル側 GMU/HFI・レジスタ初期化シーケンスの実機検証が別途必要です。

---

## 2. 動的プロファイル選択の優先順位と安全設計 (`epi_profile_select.hxx`)

起動時（`PASSIVE_LEVEL`）に `EpiQueryAcpiDsdAndResolve` → `EpiResolveRuntimeProfiles` が以下の優先順位で **SoC プロファイル** と **パネルプロファイル** を決定します（上位が優先）：

1. **Registry 上書き**（最高優先）：`<Device Parameters>\EpiSocOverride` / `EpiPanelOverride`（`REG_SZ`、例：`"SM8250"`, `"generic-uefi-gop"`）
2. **ACPI 6.x `_DSD` Device Properties**：標準 UUID `daffd814-6eba-4d8c-8a91-bc9bbf4aa301` による個別上書き（全数値に安全クランプを適用）
3. **PnP / ACPI ハードウェア ID**：`IoGetDeviceProperty(DevicePropertyHardwareID)` で取得した `AKATxxxx` から自動選択
4. **コンパイル時既定値（Fail-Closed）**：HWID 未取得時は `spacewar` 互換（`SM7325` + `spacewar-rm692e5`）。未知の非空 HWID は **必ず安全な `generic-uefi-gop`** を選択。万一プロファイル検証（`EpiValidateSocProfile` / `EpiValidatePanelProfile`）に失敗した場合は安全な既定値へ自動退避します。

### Day-1 表示安全ゲート (`generic-uefi-gop`)

`EpiSelectPanelProfileForHwid()` は **`ACPI\AKAT0001` / `SUBSYS_IDP07325`（Nothing Phone (1) `"spacewar"`）以外では必ず `g_EpiPanelGenericGop` を返します**：

- `SupportsDcs = 0`, `SupportsBrightness = 0`, `SupportsPanelPower = 0`, `SupportsDynamicRefresh = 0`, `SupportsDsiBoost = 0`
- ボード固有の DSI PHY/PLL/DCS/GPIO レジスタ書き込みを一切行わず、**UEFI GOP フレームバッファ（＋オプトインで MDP `VIG0` スキャンアウト）** で安全にデスクトップを表示します。

---

## 3. 新規 WoA 端末への移植ステップ

### Step 1: UEFI / ACPI DSDT の準備

1. **GPU0 ノードの `_HID` を変更**し、公式 Qualcomm ドライバ（`qcdxkm*.sys`）との二重バインドを防ぎます。
   - 対象 SoC に対応する表の `_HID`（例：SM8250 なら `"AKAT8250"`）を `GPU0` に設定してください。
   - `Epinephrine.inf` は意図的にクラスコード一致（`_CLS 03/00/00`）を除外しているため、明示した `AKATxxxx` 以外には絶対にバインドしません。
2. **Adreno SMMU（`MMU1`）の所有権を Epinephrine へ分離**：
   - `GPU0` の `_DEP` から `MMU1` を外し、`MMU1` の `_STA` を `0` に設定します（Apps 側 `IMM1` は `_STA = 0x0F` を維持）。
   - 参考：[platform/MANIFEST.md](../platform/MANIFEST.md)

### Step 2: ACPI `_DSD` デバイスプロパティ記述例（任意・微調整用）

同一 SoC でもスピードビンやボード差分（GMEM / 最大クロック / MMIO ベース等）がある場合は、DSDT の `Device (GPU0)` 内に標準 ACPI 6.x `_DSD` を追加することで **ドライバ再ビルド無し** で上書きできます。

```asl
Device (GPU0)
{
    Name (_HID, "AKAT8250")
    Name (_UID, 0)

    Name (_DSD, Package () {
        ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package () {
            Package (2) { "epinephrine,soc-name",    "SM8250" },
            Package (2) { "epinephrine,chip-id",     0x06050002 },
            Package (2) { "epinephrine,gpu-id",      650 },
            Package (2) { "epinephrine,gmem-bytes",  0x00120000 },   // 1152 KiB (64 KiB 整列)
            Package (2) { "epinephrine,va-bits",     36 },           // 32..48 にクランプ
            Package (2) { "epinephrine,max-freq-hz", 587000000 },    // 100 MHz..2 GHz にクランプ
            Package (2) { "epinephrine,gpu-base",    0x03D00000 },
            Package (2) { "epinephrine,gmu-base",    0x03D6A000 },
            Package (2) { "epinephrine,gpu-cc-base", 0x03D90000 },
            Package (2) { "epinephrine,smmu-base",   0x03DA0000 },
            Package (2) { "epinephrine,panel-name",  "generic-uefi-gop" },
        }
    })
}
```

#### 対応 `_DSD` キーと安全クランプ規則

| キー名 | 型 | 許容範囲 / クランプ規則 |
|---|---|---|
| `epinephrine,soc-name` | String | `g_EpiSocProfiles` 内の名前（大文字小文字無視）と一致した場合にベース SoC を切替 |
| `epinephrine,panel-name` | String | `"generic-uefi-gop"` / `"spacewar-rm692e5"`（一致時のみ適用） |
| `epinephrine,chip-id` | Integer (u32) | 非 0 |
| `epinephrine,gpu-id` | Integer (u32) | `600 .. 999` |
| `epinephrine,gmem-bytes` | Integer (u32) | `64 KiB .. 16 MiB` にクランプし `64 KiB` 境界へ切り捨て整列 |
| `epinephrine,va-bits` | Integer (u32) | `32 .. 48` にクランプ（KMD `EPI_GPUVA_BITS` を上限として報告） |
| `epinephrine,max-freq-hz` | Integer (u32) | `100 MHz .. 2 GHz` にクランプ |
| `epinephrine,gpu-base` / `gmu-base` / `gpu-cc-base` / `smmu-base` | Integer (u32/u64) | 4 KiB ページ整列かつ `0x00100000 .. 0x0000FFFFFFFF0000` のみ受理 |

### Step 3: Qualcomm GPU ファームウェアの配置

本リポジトリは 100% OSS（MIT / MS-PL）のためファームウェアを同梱しません。端末の純正パーティションや `linux-firmware` から正規入手し、端末の **`C:\Epinephrine\fw\`** へ配置してください。

| SoC | SQE (`SqeFwName`) | GMU (`GmuFwName`) | ZAP (`ZapFwName`) | 備考 |
|---|---|---|---|---|
| `SM7325` | `a660_sqe.fw` | `a660_gmu.bin` | `a660_zap.elf` | 実機検証済み (`spacewar`) |
| `SM8150` | `a630_sqe.fw` | `a640_gmu.bin` | `a640_zap.mbn` | 端末 OEM 署名済み ZAP が必要 |
| `SM8250` | `a650_sqe.fw` | `a650_gmu.bin` | `a650_zap.mbn` | 同上 |
| `SM8350` | `a660_sqe.fw` | `a660_gmu.bin` | `a660_zap.mbn` | 同上 |
| `SC8280XP` | `a660_sqe.fw` | `a660_gmu.bin` | `a690_zap.mbn` | 同上（8cx Gen 3 / Dev Kit 2023） |
| `SM8450` | `a730_sqe.fw` | `gmu_gen70000.bin` | `a730_zap.mbn` | Adreno 7xx Gen 1 |
| `SM8550` | `gen70200_sqe.fw` | `gmu_gen70200.bin` | `gen70200_zap.mbn` | Adreno 7xx Gen 2 |
| `SM8650` | `gen70900_sqe.fw` | `gen70900_gmu.bin` | `gen70900_zap.mbn` | Adreno 7xx Gen 3 |
| `X1E80100` | `gen70500_sqe.fw` | `gen70500_gmu.bin` | `qcdxkmsuc8380.mbn` | ノート PC 機種別 OEM 署名 ZAP に差し替え |
| `SM8750` | `gen80000_sqe.fw` | `gen80000_gmu.bin` | `gen80000_zap.mbn` | Adreno 8xx Gen 1（実験的） |

> [!WARNING]
> **ZAP シェーダは端末 OEM の TrustZone 鍵で署名されている必要があります。** 他機種用の ZAP を配置すると SCM PAS 認証（PAS ID = 13）が失敗し GPU はセキュアモードを抜けられません。

### Step 4: ドライバ導入・段階的ブリングアップ（安全手順）

1. **テスト署名・証明書導入**：[docs/INSTALL_GUIDE.md](INSTALL_GUIDE.md) に従い `testsigning=Yes` とテスト証明書登録を実施します。
2. **強制バインド**：Microsoft 標準 `display.inf` よりテスト署名のランクが低いため、`UpdateDriverForPlugAndPlayDevicesW(..., "ACPI\\AKATxxxx", ..., INSTALLFLAG_FORCE)` で強制適用します。
3. **Day-1 表示専用モード（`EpiWddmMode = 0`）で確認**：
   - まず `generic-uefi-gop` のまま Windows デスクトップが 60 Hz で正常起動することを確認します。
   - 必要に応じて `<Device Parameters>\EpiSocOverride` / `EpiPanelOverride`（`REG_SZ`）で強制切替できます。
4. **GPU 読み取り診断（`EpiGpuProbe = 1`・ワンショット）**：
   - `EpiDiag\GpuProbe` で `GPU_CC` / `GMU` / `SMMU` の MMIO が正常応答し、SError が出ないことを確認します。
5. **WDDM 2.2 段階投入（`EpiWddmMode = 2` ワンショット → `3` 永続）**：
   - `EpiWddmMode = 3` は **2 ストライク自動降格**（15 秒安定稼働できなかった場合、2 回連続で自動的に表示専用 `WddmMode = 0` へフォールバック）を備えています。
   - 新規 SoC の初回テスト時は、まず `C:\ProgramData\Epinephrine\umd.cfg` で `ForceWarp=1` または特定テストアプリのみ（`VkApps=epivkprobe.exe`）に絞ることを推奨します。

### Step 5: Turnip 動的ハンドシェイク確認 (`EPI_ESCAPE_QUERY_GPU_INFO`)

Mesa Turnip（`src/turnip/tu_knl_epinephrine.cc`）は起動時に KMD へ `D3DKMTEscape`（`Op = 4`, 128 B 固定 ABI）を発行し、アクティブな SoC プロファイルから以下を動的取得します：

- `ChipId`, `GpuId`, `GmemSizeBytes`, `GmemBase`, `CcuCount`, `VaBits`, `MaxFreqHz`, `Features`, `SocId`, `PanelId`, `AdapterName`

確認手順：
1. `epivkprobe.exe` を実行し、Turnip ログに以下が出ることを確認します：
   ```text
   TU: info: epinephrine: KMD GPU info chip_id=0x........ gpu_id=... gmem=...KB
   ```
2. `epivkprobe.exe --wsi-test` および `epivkprobe.exe --sparse-test` で描画・WSI・Sparse VMA を検証します。
3. **UBWC 設定の注意**：現在 `tu_knl_epinephrine.cc` では `SM7325` (`0x06030500`) のみ `highest_bank_bit=14` を明示指定し、他 SoC は `freedreno_devices.py` の既定値（`highest_bank_bit=0` → Mesa テーブル参照）へフォールバックします。実機でテクスチャタイル崩れが出た場合は、実機の DDR チャネル構成に合わせて `highest_bank_bit`（14/15/16）と `macrotile_mode` を確認してください。

---

## 4. 新規 SoC / パネルをソースへ追加するチェックリスト

1. **値採取元**：
   - `akatsuki-vendor/mesa/src/freedreno/common/freedreno_devices.py`：`chip_id`, `gpu_id`, `gmem_size`, `num_ccu`, `highest_bank_bit`
   - Linux mainline `drivers/gpu/drm/msm/adreno/a6xx_catalog.c`（または `a7xx_catalog.c` / `a8xx_catalog.c`）：`sqe`/`gmu`/`zap` ファイル名
   - Linux mainline `arch/arm64/boot/dts/qcom/<soc>.dtsi`：`gpu`, `gmu`, `gpucc`, `adreno_smmu` の物理アドレス・サイズ・OPP 周波数
2. **プロファイル追加**：
   - `src/epinephrine/epi_soc_profile.hxx` に `EPI_SOC_<NAME>`（末尾追加・既存番号不変）と `g_EpiSoc<Name>`（実機確認前は必ず `ReferenceOnly = 1u`）を追加し、`EpiFindSocProfileByHwid` へ `AKATxxxx` を登録。
   - `src/epinephrine/Sample/Epinephrine.inf` の `[Akatsuki.NTarm64.10.0...16299]` と `[Strings]` へ新 HWID を追加。
3. **ホスト単体テスト & INF 検証（必須）**：
   ```bat
   cmd /c tools\smmu_test\build.cmd H
   "<WDK>\Tools\<version>\x64\infverif.exe" /w src\epinephrine\Sample\Epinephrine.inf
   ```
   - `profile_test.exe` を含む全ホストテストスイートが **0 failures / 0 warnings (`/W4 /WX`)**、かつ `InfVerif.exe /w` が **0 errors / 0 warnings** であることを確認してから実機テストへ進みます。
