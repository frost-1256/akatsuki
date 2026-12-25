# Nothing Phone (1) WoA ＋ Akatsuki Epinephrine 導入・再インストール完全ガイド

対象：Nothing Phone (1)（A063 / `spacewar` / SM7325 / Adreno 642L）、Windows 11 ARM64 **22H2**、**2026-12-25（Epinephrine v150 / IRM 修正済み UEFI）基準**。

この文書は「イチからの導入」と「Windows 再インストール時に Wi-Fi や起動で二度と詰まらない再現手順」をまとめた実行マニュアルです。背景・他サブシステムの詳細やバイナリパッチ表は [spacewar-woa](https://github.com/frost-1256/spacewar-woa) を参照してください。

---

## 0. 必要なリポジトリと役割

| リポジトリ / 成果物 | 役割 | 必須ブランチ / バージョン |
|---|---|---|
| [frost-1256/Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) | UEFI（`Mu-spacewar.img`） | **`test/v34b-akat-irm-fix`**（`200bed8`：DSDT v34-akat ＋ **BugCheck 0x101 根治**） |
| [frost-1256/Silicium-ACPI](https://github.com/frost-1256/Silicium-ACPI) | ACPI DSDT（上記 UEFI に同梱） | `test/v34-akat`（Bluetooth 修正 v21 ＋ WPSS→SSDD `_DEP` v32 ＋ `GPU0=AKAT0001` ＋ `MMU1/IMM1` 非表示） |
| [frost-1256/spacewar-woa](https://github.com/frost-1256/spacewar-woa) | 導入文書・WLAN パッチ仕様・**`tools/spacewar-kit/`** | `main`（バックアップ／復元／22 項目診断スクリプト） |
| [frost-1256/spacewar-ft3680](https://github.com/frost-1256/spacewar-ft3680) | FT3680 タッチ ＋ TSCP レール保護ドライバ | v3 以降（GPIO52–55 自動復元込み） |
| **本リポジトリ（Akatsuki）** | オープンソース表示・WDDM 2.3 GPU ドライバ（`Epinephrine`） | `main`（v150 以降） |
| 別途入手するもの（非同梱） | Windows 11 ARM64 22H2 ISO、SM7325/A52s ドライバパック、Nothing 純正ファームウェア（`a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.mbn` / `bdwlan.elf` 等）、自分のテスト署名証明書 | — |

> **最重要ルール（復旧経路）**
> - UEFI は毎回 **`fastboot boot Mu-spacewar.img`** で RAM から起動します（`fastboot flash` しない）。Android とリカバリは維持されます。
> - 再インストールや実験の前に、稼働中の Windows から **`spacewar-backup.ps1`** で設定一式を PC 側へ退避しておきます（パスワード・証明書秘密鍵・プロプラバイナリは含まれません）。

---

## 1. 事前準備：稼働中端末からの設定バックアップ（再インストール前）

再インストールで最も苦しむのは、**`dism /Export-Driver` だけでは復元されないレジストリ設定（Wi-Fi の PILC / WPSS / QcTrEE / `fwVersion` や `ConfigFlags`）が消えること**です。壊す前・再インストール前に必ず 1 回取得します。

```powershell
# PC 側から WinRM 経由でバックアップ（リポジトリ外のフォルダへ保存）
powershell -ExecutionPolicy Bypass -File ..\spacewar-woa\tools\spacewar-kit\spacewar-backup.ps1 `
  -ComputerName 192.168.1.171 `
  -CredentialXml "$env:USERPROFILE\phone_cred.xml" `
  -OutDir "C:\Users\spring\Desktop\spacewar_woa\backups\spacewar-latest"
```

これで `qctree_params.reg`、`pilc_qcom06e0.reg`、`wpss_qcom0ae2.reg`、`ssdd_qcom0a20.reg`、`wlan_net_class.reg`、`bcd_enum.txt`、`pnputil_drivers.txt`、`manifest.json` が保存されます（ガジェットモードで `R:\` / `Y:\` をマウントしたオフライン採取にも対応）。

---

## 2. イチからの Windows 11 ARM64 展開（オフライン・ガジェットモード）

端末をリカバリの USB Mass Storage（ガジェットモード）で接続し、電話の **WIN（例：`R:\`）** と **ESP（例：`Y:\`）** だけを確実に特定してから作業します（PC 自身のドライブを誤操作しないこと）。

### 2.1 イメージ展開と BCD 作成

```bat
dism /Get-WimInfo /WimFile:I:\sources\install.wim
dism /Apply-Image /ImageFile:I:\sources\install.wim /Index:<ARM64_INDEX> /ApplyDir:R:\
bcdboot R:\Windows /s Y: /f UEFI
```

※ PC 側 `bcdboot` が ARM64 ソースで失敗する場合は、ホスト `C:\Windows` をテンプレートに `bcdboot C:\Windows /s Y: /f UEFI` を実行したのち、`R:\Windows\Boot\EFI\bootmgfw.efi` を `Y:\EFI\Microsoft\Boot\bootmgfw.efi` と `Y:\EFI\Boot\bootaa64.efi` へ上書きコピーして `bcdedit /store Y:\EFI\Microsoft\Boot\BCD` で `device` / `osdevice` を `partition=R:` に合わせます。

### 2.2 ドライバパック準備（Wi-Fi パッチ必須 2 点）

1. 原本 SM7325 パックのハッシュを `spacewar-woa/patches/patches.json` と照合。
2. **Wi-Fi が起動するための必須 2 点（どちらか欠けると開始しない）**：
   - `qcwlan7325.sys` に `sarv2-allow` パッチを適用：
     ```console
     python3 ..\spacewar-woa\patches\apply_patches.py qcwlan7325.sys sarv2-allow
     ```
   - UTF-16LE の `qcwlan7325.inf` で `WlanFWVer` を `00228` → **`00816`** に変更。
   - 変更後、必ず対象カタログ（`.cat`）を `inf2cat` 等で再生成し、自分のテスト証明書で `.sys` と `.cat` を再署名する（古い `.cat` を流用しない）。
3. オフラインでドライバパック（＋ FT3680 タッチドライバ ＋ 署名済み Epinephrine）を注入：
   ```bat
   dism /Image:R:\ /Add-Driver /Driver:<PREPARED_DRIVERS_DIR> /Recurse /ForceUnsigned
   ```

### 2.3 再インストール時の全地雷を一括適用（`spacewar-apply.ps1`）

ここで **`spacewar-apply.ps1`** を管理者 PowerShell で実行し、Wi-Fi・起動・アカウント・BCD の全設定をオフライン適用します：

```powershell
powershell -ExecutionPolicy Bypass -File ..\spacewar-woa\tools\spacewar-kit\spacewar-apply.ps1 `
  -OfflineWinRoot R:\ `
  -OfflineEspRoot Y:\ `
  -BackupDir "C:\Users\spring\Desktop\spacewar_woa\backups\spacewar-latest" `
  -FixPwdLastSet
```

この 1 コマンドで以下が自動設定されます（中身を確認したいときは `-DryRun` を付けます）：

| 項目 | 設定内容 | 防げるトラブル |
|---|---|---|
| BCD | `testsigning=Yes`, `nointegritychecks=Yes`, `debug=No`, `numproc` 削除 | 署名拒否・KD 待機ハング・不要な 4 コア制限 |
| ブート無効 5 デバイス | `QCOM0A1B`(ADSP) / `QCOM0A1C`(AMSS) / `QCOM0A1E`(QSM) / `QCOM0AB0`(CDSP) / `QCOM0A36`(旧 GPU0) に `ConfigFlags=1` | ブート時 BugCheck 0x0A・不要サブシステム暴走 |
| サービス開始種別 | `qci2c Start=4`, `cnghwassist Start=4`, `QcTrEE Start=3` | WHEA `0x124`・ドライバ再導入時の `qci2c=3` 戻り |
| `QcTrEE\Parameters` | `FSListener=0`, `QseeLogBuffer=0`, 実績ある 3 つの `SecureServices` のみ有効 | SCM 連携時のブート停止 |
| Wi-Fi `PILC` / `WPSS` / `SSDD` | `pilc_qcom06e0.reg`, `wpss_qcom0ae2.reg`, `ssdd_qcom0a20.reg` をオフラインハイブへ復元 | **再インストール後に Wi-Fi アダプタ自体が出ない問題** |
| WLAN `fwVersion` | Net クラスキーで `fwVersion=00816`, `GlobalDebugLogOutput=0` | ファームウェア版ゲート不一致・ログ過多による極端な低速化 |
| `SleepStudyDisabled` | `Control\Power\SleepStudyDisabled=1` | 画面オン時の BugCheck `0xA0 (0x605)` |
| SAM `PwdLastSet` | RID >= 1000 の `PwdLastSet=0` を現在時刻へ修復 | 無人セットアップ後の WinRM 拒否（`0xC0000071`）・自動ログオン停止 |

### 2.4 初回起動前の自動チェック（`spacewar-doctor.ps1`）

ガジェットを外す前に必ず実行し、`FAIL` が 0 件であることを確認します：

```powershell
powershell -ExecutionPolicy Bypass -File ..\spacewar-woa\tools\spacewar-kit\spacewar-doctor.ps1 `
  -OfflineWinRoot R:\ -OfflineEspRoot Y:\
```

---

## 3. 初回起動・証明書信頼・WinRM 固定 IP

1. fastboot から **IRM 修正済み UEFI** を RAM 起動します：
   ```console
   fastboot boot Mu-spacewar.img
   ```
   - 必ず **`test/v34b-akat-irm-fix`（`200bed8` 以降）** のイメージを使います。旧 UEFI では 8 コア稼働時に BugCheck `0x101 (CLOCK_WATCHDOG_TIMEOUT)` が起きます。
2. Windows にサインインしたら、自分のテスト証明書（公開鍵 `.cer` のみ、秘密鍵は電話に置かない）を信頼ストアへ入れます：
   ```powershell
   Import-Certificate -FilePath C:\certs\spacewar_test.cer -CertStoreLocation Cert:\LocalMachine\Root
   Import-Certificate -FilePath C:\certs\spacewar_test.cer -CertStoreLocation Cert:\LocalMachine\TrustedPublisher
   ```
3. Wi-Fi に接続し、リモート開発を安定させるため**スマホ側 Wi-Fi を固定 IP（例：`192.168.1.171`）**にして WinRM を有効化します。
   - PC 側の管理者コマンドプロンプトで 1 回だけ TrustedHosts を登録しておきます：
     ```cmd
     reg add "HKLM\SOFTWARE\Microsoft\Windows\CurrentVersion\WSMAN\Client" /v trusted_hosts /t REG_SZ /d "192.168.1.*" /f /reg:64
     ```
4. オンライン診断で **22 PASS / 0 FAIL** を確認します：
   ```powershell
   powershell -ExecutionPolicy Bypass -File ..\spacewar-woa\tools\spacewar-kit\spacewar-doctor.ps1 `
     -ComputerName 192.168.1.171 -CredentialXml "$env:USERPROFILE\phone_cred.xml"
   ```

---

## 4. Akatsuki Epinephrine のビルド・署名・実機導入

### 4.1 ホストテストと ARM64 Release ビルド（PC 側）

EWDK ISO をマウント（例：`H:\`）した状態でリポジトリ直下から実行します：

```powershell
# 1. Python テスト（7 件）＋ C++ ホストテスト（全 10 スイート）
python tools\test_read_w3c.py
cmd /c tools\smmu_test\build.cmd H

# 2. ARM64 Release ビルド（epiumd.dll + Epinephrine.sys + スタック検査 + IRQ 配置検査）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 -Configuration Release

# 3. テスト署名（CurrentUser\My の自分の証明書）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_epinephrine.ps1 -Configuration Release
```

※ `sign_epinephrine.ps1` 末尾の `signtool verify /pa` は PC 側にテストルート証明書が入っていないため終了コード 1 になりますが、`sign_exit[Epinephrine.sys/epiumd.dll/epinephrine.cat]=0` であれば署名成功です。

### 4.2 実機への強制バインド（重要：`pnputil` だけでは負ける）

`ACPI\AKAT0001` には Microsoft 署名の inbox `display.inf`（ランク `00FB2006`）も一致するため、テスト署名の Epinephrine（ランク `00FF0004`）は `pnputil /add-driver /install` だけでは「Outranked」でバインドされません。

そのため、電話側で `UpdateDriverForPlugAndPlayDevicesW(..., "ACPI\AKAT0001", ..., INSTALLFLAG_FORCE)` を使います（`spacewar-apply.ps1` に内蔵済み）：

```powershell
powershell -ExecutionPolicy Bypass -File C:\spacewar-kit\spacewar-apply.ps1 `
  -Local -EpinephrineInf C:\epinephrine\Epinephrine.inf
```

これで `ACPI\VEN_AKAT&DEV_0001&SUBSYS_IDP07325&REV_0118\0` が **Epinephrine Display (Akatsuki)**（バージョン `20.0.2.xxx`、Status `OK`）へ切り替わります。

---

## 5. GPU / WDDM モードの安全な実行（すべてワンショット）

既定起動は常に安全な **表示専用モード（`WddmMode=0`）** です。GPU / WDDM 機能はすべて**ワンショット**（ハードウェアに触れる前にドライバ自身がレジストリを 0 へ戻して `ZwFlushKey`）なので、万一クラッシュしても次回起動は自動で表示専用へ戻ります。

| 試験モード | レジストリ設定（`Services\Epinephrine` / `Device Parameters`） | 内容 |
|---|---|---|
| 表示専用（既定） | すべて 0 | 内蔵パネル正常表示、VSync、輝度制御 |
| W-3c GPU Paging | `EpiWddmMode=2`, `EpiWddmProfile=2`, `EpiGpuProbe=0xBFFFFE80`, `EpiGpuProbe2=0x7FFFF` | FILL/COPY GPU ページング + IRQ フェンス |
| W-4a GPU 2D-blit スキャンアウト | 上記 + `EpiGpuProbe2=0x47FFFF` | VidMem → UEFI FB を GPU 2D-blit でスキャンアウト |
| W-4b ゼロコピー MDP Flip | `EpiWddmMode=2`, `EpiWddmProfile=2`, `EpiW4bFlip=1` | `VIG0` 物理アドレス直接切替（CPU/GPU コピーなし） |
| W-5a ユーザーモード PM4 IB1 | `EpiWddmMode=2`, `EpiWddmProfile=2`, `EpiGpuProbe=0xBFFFFE80`, `EpiGpuProbe2=0x87FFFF` | `CP_SET_PROTECTED_MODE(1)` 付きユーザー IB1 実行（`epiprobe --pm4`） |

※ **1 ブート 1 GMU 起動ルール**：コールド RSCC 前提のため、GPU セッション（`EpiGpuProbe != 0`）を終了したあと再度 GPU セッションを始める場合は 1 回再起動（`fastboot boot Mu-spacewar.img`）してください。CPU-only WDDM と W-4b は同一ブート内で何度でも再起動できます。
※ **GPU ファームウェア配置**：GMU/GPU 試験を行うには、Nothing 純正ファームウェアから抽出した `a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.mbn` を端末側の既定パスへ配置しておく必要があります（リポジトリには含めません）。

---

## 6. よくあるハマりどころ（クイック対処）

| 症状 | 原因と対処 |
|---|---|
| 再インストール後に Wi-Fi アダプタが出ない | `pilc_qcom06e0.reg` / `wpss_qcom0ae2.reg` / `qctree_params.reg` 未復元、または DSDT が v32 未満。`spacewar-apply.ps1`＋`spacewar-doctor.ps1` で確認 |
| Wi-Fi が Code 10 / 開始失敗 | `qcwlan7325.sys` の `sarv2-allow` パッチ忘れ、CAT 再生成忘れ、または `fwVersion != 00816` |
| ブート直後に BugCheck `0x0A` | DSDT に `WPSS _DEP = SSDD` が無い（v32 未満）、または ADSP (`QCOM0A1B`) の `ConfigFlags` が 0 |
| ブート中または高負荷で `0x101 CLOCK_WATCHDOG_TIMEOUT` | 旧 UEFI を起動している。**`test/v34b-akat-irm-fix`（`200bed8` 以降）** の `Mu-spacewar.img` を使う |
| WinRM が `0xC0000071` / パスワード期限切れで拒否 | SAM の `PwdLastSet=0`。オフラインで `spacewar-apply.ps1 -FixPwdLastSet` を実行 |
| WinRM が `ServerNotTrusted` で拒否 | PC 側の `TrustedHosts` にスマホ IP が無い。スマホを固定 IP にするか PC 側へ `192.168.1.*` を登録 |
| `pnputil /add-driver /install` でも Basic Display のまま | Microsoft 署名 `display.inf` にランク負けしている。`spacewar-apply.ps1 -Local -EpinephrineInf ...` で強制バインド |
| 電話のダンプをホスト PC の WinDbg / `kd.exe` で開いたら PC が落ちた | 既知の現象（過去 3 回発生）。ダンプ解析は Python 等の読み取り専用スクリプトで行う |
