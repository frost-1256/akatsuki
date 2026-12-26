# Epinephrine プラットフォーム依存マニフェスト

**Akatsuki / Epinephrine（表示・GPU ドライバ）** が動作するために依存する、ドライバ本体の外側（UEFI / ACPI / 署名 / ファームウェア / 電源モデル）の設定一覧です。OS 本体の設定は [spacewar-woa](https://github.com/frost-1256/spacewar-woa) を参照してください。

## 1. UEFI / ACPI DSDT 依存（GPU・SMMU ノード）

| 項目 | 内容 | 状態 |
|---|---|---|
| UEFI ベース | [frost-1256/Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) **`main`**（`9f69c835`、`200bed8` 取り込み済み：BugCheck `0x101` IRM スタブ修正） | **実機検証済み（8 コア全開）** |
| ACPI DSDT | [frost-1256/Silicium-ACPI](https://github.com/frost-1256/Silicium-ACPI) **`main`**（`971bba6` / `v34b-akat`） | 実機稼働中 |
| GPU0 `_HID` | `QCOM0A36` → **`AKAT0001`**（旧公式 `qcdxkm7325` と物理的に分離し二重バインドを防止） | 実機稼働中 |
| Adreno SMMU（`MMU1`） | GPU0 の `_DEP` から `MMU1` を外し `MMU1` の `_STA=0`（Adreno SMMU は Epinephrine が直接所有、`IMM1` は `_STA=0x0F` を維持） | 実機稼働中 |

DSDT 差分ファイルは [platform/dsdt/](dsdt/) に格納。UEFI は `fastboot boot Mu-spacewar.img`（RAM 起動・未フラッシュ）を前提とする。

## 2. 署名・バインド・外部ファームウェア前提

| 項目 | 内容 | 状態 |
|---|---|---|
| BCD テスト署名 | `testsigning=Yes`（テスト署名済み `.sys` / `.dll` の読み込みに必須） | 必須 |
| テスト証明書の信頼 | 自分のテスト証明書（公開鍵 `.cer` のみ、秘密鍵は PC 側保持）を電話の `LocalMachine\Root` と `LocalMachine\TrustedPublisher` へ登録 | 必須 |
| 旧公式 GPU の無効化 | `VEN_QCOM&DEV_0A36`（`qcdxkm7325`）を `ConfigFlags=1` で無効維持 | 必須 |
| ドライバの強制バインド | Microsoft 署名 `display.inf`（ランク `00FB2006`）がテスト署名（`00FF0004`）に勝つため、`UpdateDriverForPlugAndPlayDevicesW(..., "ACPI\AKAT0001", ..., INSTALLFLAG_FORCE)` で強制適用する | [docs/INSTALL_GUIDE.md](../docs/INSTALL_GUIDE.md) 参照 |
| UMD DLL のサンドボックス権限 | `System32\epiumd_vk.dll` と `vulkan_freedreno.dll` に `S-1-15-2-1:(RX)`（AppContainer）と `S-1-15-2-2:(RX)`（LPAC）を付与 | 必須 |
| GPU ファームウェア blob | `a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.elf` は利用者が正規入手して端末の `C:\Epinephrine\fw\` へ配置（リポジトリ非同梱） | GPU 実行に必須 |

## 3. ドライバ側レジストリと安全規則

- Epinephrine 自身の設定値は自ドライバキー配下と `C:\ProgramData\Epinephrine\umd.cfg` に閉じ、他ドライバ（`HKLM\SOFTWARE\QCOM\Drivers\DxKMD` 等）に依存しない。
- `EpiWddmMode=3` は **2 ストライク自動降格**（15 秒連続正常稼働でクリア、2 回失敗で次回から表示専用 `WddmMode=0`）、試験フラグ（`EpiWddmMode=2` / `EpiGpuProbe` 等）は **ワンショット**（ハードウェアアクセス前に 0 へ書き戻し＋`ZwFlushKey`）。

## 4. 電源管理・温間再起動 — 将来課題 `W-7a` / `W-7b`

| 項目 | 内容 | 状態 |
|---|---|---|
| `W-7a` GPU 温間再起動（PEP0 不要） | `a6xx_rpmh_start` による RSCC sleep 復帰＋TZ ZAP 温間再利用（`0x14FF`）＋ブート隔離ゲート＋TDR 自動復帰・Admin ライブ温間再起動 Escape | **完了・実機検証済み**（`v20.0.2.189`、3 回連続ライブ温間再起動＋`epid3dtest` 37/38・`epiprobe` PASS） |
| `W-7b` 表示系 D3/D0・PEP0/PoFx 連携 | `\_SB.PEP0`（`G0MD`/`G4MD`/`G5MD`：表示系のみ）と PoFx / `DxgkDdiSetPowerState`＋DSI/DSC/OLED パネル再初期化による完全スリープ復帰 | 未着手 |
