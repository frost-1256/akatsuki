# プラットフォーム設定マニフェスト

Epinephrine が動作するために必要な、ドライバ本体の外側にあるプラットフォーム側設定の一覧。イチからの導入や再インストール時は、このマニフェストと [導入・再インストール完全ガイド](../docs/INSTALL_GUIDE.md) に沿って設定を再現する。

「ドライバが依存する設定が外に散らばっていると、欠落に気づけないまま黙って壊れる」— 2026-11-07 の再インストール事故の教訓から、この一覧を正本として版管理し、自動適用・検証スクリプト（[spacewar-woa `tools/spacewar-kit/`](https://github.com/frost-1256/spacewar-woa/tree/main/tools/spacewar-kit)）と突き合わせる。

## 1. UEFI / DSDT（2026-12-25 更新）

| 項目 | 内容 | 状態 |
|---|---|---|
| UEFI ベース | `frost-1256/Mu-Silicium` ブランチ **`test/v34b-akat-irm-fix`**（コミット `200bed8`） | **実機検証済み（8 コア全開）** |
| **BugCheck 0x101 根治（IRM スタブ修正）** | `QcomPkg/Library/ErrataPatchesLib/ShellCode.h` の callee-saved `x20/x21/x22` 破壊（`DAIF.I` リーク）を `x11/x12/w13` へ修正 | **根治確認済み**（`numproc 4` 緩和策は不要） |
| GPU0 `_HID` | `QCOM0A36` → `AKAT0001`（自作用 ID） | v33-akat 以降（実機稼働中） |
| GPU0 `_DEP` / `MMU1`・`IMM1` | GPU0 の `_DEP` から MMU1・IMM1 を外し、`MMU1`/`IMM1` の `_STA=0`（Adreno SMMU は Epinephrine が直接所有） | v34-akat 以降（実機稼働中） |
| WPSS / Bluetooth 基盤 | v21（Bluetooth Serial Bus RevisionID 2→1）＋ v32（WPSS `_DEP` = SSDD、起動時 0x0A 防止）を内包 | 実機稼働中 |

DSDT 差分ファイルは [platform/dsdt/](dsdt/) に格納。`fastboot boot Mu-spacewar.img`（RAM 起動・未フラッシュ）を前提とする。

## 2. Wi-Fi・サブシステム・OS 側の必須設定（再インストール時の再現項目）

`dism /Export-Driver` だけでは復元されず、欠けると Wi-Fi 死亡やブートクラッシュを起こす項目。すべて `spacewar-woa/tools/spacewar-kit/` の `spacewar-backup.ps1` / `spacewar-apply.ps1` / `spacewar-doctor.ps1` で自動バックアップ・適用・検証できる。

| 項目 | 必須値 | 欠落時の症状 |
|---|---|---|
| BCD | `testsigning=Yes`, `nointegritychecks=Yes`, `debug=No`, `numproc` なし（8 コア） | テスト署名ドライバ拒否・KD 待ちハング |
| ブート無効デバイス（`ConfigFlags=1`） | `QCOM0A1B`（ADSP）、`QCOM0A1C`（AMSS）、`QCOM0A1E`（QSM）、`QCOM0AB0`（CDSP）、`VEN_QCOM&DEV_0A36`（旧 GPU0） | ブート時 BugCheck 0x0A 等 |
| サービス開始種別 | `qci2c` `Start=4`、`cnghwassist` `Start=4`、`QcTrEE` `Start=3` | WHEA `0x124`、ドライバ再導入時の `qci2c=3` 戻り |
| `Services\QcTrEE\Parameters` | `FSListener=0`、`QseeLogBuffer=0`、有効な `SecureServices` は実績ある 3 件のみ（`qcom.tz.winsecapp`, `{AE865C08-...}`, `{Eb3c7242-...}`） | SCM 連携時のブート停止 |
| Wi-Fi `PILC` / `WPSS` / `SSDD` | `Enum\ACPI\QCOM06E0`（`IMEM/PGCM/PilConfig/SubsystemLoad\WPSS`）、`Enum\ACPI\QCOM0AE2`（`Desktop\0/Mappings/PDInfo/Resources`）、`QCOM0A20` | **再インストール後に Wi-Fi アダプタ自体が列挙されない** |
| WLAN ドライバ＆ゲート | `qcwlan7325.sys` へ `sarv2-allow` パッチ＋再署名 CAT、`WlanFWVer=00816`（Net クラスキー `fwVersion=00816`）、`GlobalDebugLogOutput=0` | Wi-Fi 開始失敗（Code 10）・極端な低速化 |
| 電源 / SleepStudy | `Control\Power\SleepStudyDisabled=1` | 画面オン時の BugCheck `0xA0 (0x605)` |
| SAM `PwdLastSet` | RID >= 1000 のローカルアカウントが非ゼロ | WinRM 拒否（`0xC0000071`）・自動ログオン停止 |

## 3. 配置とバインドの前提（Epinephrine）

| 項目 | 内容 | 状態 |
|---|---|---|
| テスト証明書の信頼 | 自分のテスト証明書（公開鍵 `.cer` のみ、秘密鍵は PC 側保持）を電話の `LocalMachine\Root` と `LocalMachine\TrustedPublisher` へ登録 | 必須（再インストール時は再適用） |
| ドライバの強制バインド | Microsoft 署名 `display.inf`（ランク `00FB2006`）がテスト署名（`00FF0004`）に勝つため、`UpdateDriverForPlugAndPlayDevicesW(..., "ACPI\AKAT0001", ..., INSTALLFLAG_FORCE)` で強制適用する | **`spacewar-apply.ps1 -Local -EpinephrineInf ...` で手順化済み** |
| GPU ファームウェア blob | `a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.mbn` は利用者が正規入手して配置（リポジトリ非同梱） | GMU/GPU 試験時に使用 |

## 4. ドライバ側レジストリと安全規則

- Epinephrine 自身の設定値は自ドライバキー配下に閉じ、他ドライバ（`HKLM\SOFTWARE\QCOM\Drivers\DxKMD` 等）に依存しない。
- WDDM / GPU / W-4b / W-5a の試験フラグはすべて **ワンショット**（ハードウェアアクセス前に 0 へ書き戻し＋`ZwFlushKey`）。クラッシュ時も次起動は自動で表示専用モード（`WddmMode=0`）へ戻る。
- 公式ドライバ `qcdxkm7325` と Epinephrine は同じ表示ハードウェアへ二重バインドしない（DSDT v33-akat 以降は `_HID=AKAT0001` により物理的に分離済み）。

## 5. PEP（Platform Extension Plug-in）

| 項目 | 内容 | 状態 |
|---|---|---|
| PEP0 `Device Parameters\Resources` | Epinephrine 自身の GPU 電源モデル連携（W-7） | W-7 で設計・検証予定（現段階は GPU_CC / RSCC を直接制御） |

## 6. 参考：旧公式ドライバ（`qcdxkm7325`）側の設定（Epinephrine の依存ではない）

旧公式スタックの切り分け用記録（2026-11-07 確定版）：

- `HKLM\SOFTWARE\QCOM\Drivers\DxKMD`、`DxKMD\DISPLAY`、`DxKMD\GRAPHICS`：`WriteEDIDToReg=1`（DWORD）
- `HKLM\SOFTWARE\QCOM\Drivers\DxKMD\GRAPHICS`：`ForceActive=1`、`PreventPowerCollapse=1`
- `HKLM\SOFTWARE\QCOM\Drivers\DxKMD\GRAPHICS\A6x`：`DisableGmuACD=0x11`、`DisableICG=1`
