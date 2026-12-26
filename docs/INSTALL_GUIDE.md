# Akatsuki Epinephrine ビルド・署名・導入・運用ガイド

対象：**Akatsuki / Epinephrine**（Windows 11 ARM64 向け 100% オープンソース WDDM 2.2 表示・Adreno 642L GPU ドライバ、`v20.0.2.182` 基準）。

OS 本体の導入・再インストール・Wi-Fi 復元は [spacewar-woa/docs/install.ja.md](https://github.com/frost-1256/spacewar-woa/blob/main/docs/install.ja.md) を参照してください。

---

## 1. 前提条件（Epinephrine が必要とする土台）

| 項目 | 必須要件 |
|---|---|
| プラットフォーム／UEFI | [frost-1256/Mu-Silicium](https://github.com/frost-1256/Mu-Silicium) **`main`**（BugCheck `0x101` IRM 修正 `200bed8` ＋ DSDT `v34b-akat`：`ACPI\AKAT0001`・`MMU1` 非表示）。必ず `fastboot boot Mu-spacewar.img` で RAM 起動（`fastboot flash` しない） |
| OS 設定 | BCD `testsigning=Yes`、旧公式 GPU（`VEN_QCOM&DEV_0A36`）を `ConfigFlags=1` で無効化、自分のテスト証明書（公開鍵 `.cer` のみ）を端末の `LocalMachine\Root` と `LocalMachine\TrustedPublisher` へ登録 |
| GPU ファームウェア blob（非同梱） | Nothing 純正ファームウェアから抽出した `a660_gmu.bin` / `a660_sqe.fw` / `a660_zap.elf` を端末の `C:\Epinephrine\fw\` へ配置 |
| PC 側ビルドツール | EWDK（ISO を `H:\` 等へマウント）、LLVM（`clang-cl`, `lld-link`）、Python 3.12（Turnip / DXVK ビルド時） |

---

## 2. ホストテスト・ビルド・テスト署名（PC 側）

EWDK ISO を `H:\` にマウントした状態で、リポジトリ直下から実行します：

```powershell
# 1. ホスト単体テスト（全 12 スイート・端末接続不要）
python tools\test_read_w3c.py
cmd /c tools\smmu_test\build.cmd H

# 2. Epinephrine.sys + epiumd.dll ARM64 Release ビルド（スタック検査・IRQ 配置検査込み）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\build_epinephrine.ps1 -Configuration Release

# 3. epiumd_vk.dll ARM64 ビルド（LLVM clang-cl + libdxbc_spv.a）
cmd /c src\epinephrine\umd_vk\build_epiumd_vk.cmd

# 4. テスト署名（CurrentUser\My の自分のテスト証明書）
powershell -NoProfile -ExecutionPolicy Bypass -File tools\sign_epinephrine.ps1 -Configuration Release
```

- `sign_epinephrine.ps1` 末尾の `signtool verify /pa` は PC 側にテストルート証明書が入っていないと終了コード 1 になりますが、`sign_exit[Epinephrine.sys/epiumd.dll/epinephrine.cat]=0` であれば署名成功です。
- **Mesa Turnip（`vulkan_freedreno.dll`）** と **DXVK** のビルド手順は [src/turnip/README.md](../src/turnip/README.md) および [src/dxvk/README.md](../src/dxvk/README.md) を参照してください。

---

## 3. 実機への配備と強制バインド

### 3.1 KMD + `epiumd.dll` の強制バインド（重要：`pnputil` だけでは負ける）

`ACPI\AKAT0001` には Microsoft 署名の inbox `display.inf`（ランク `00FB2006`）も一致するため、テスト署名の Epinephrine（ランク `00FF0004`）は通常の `pnputil /add-driver /install` だけでは「Outranked」になりバインドされません。

電話側（管理者 PowerShell）で `UpdateDriverForPlugAndPlayDevicesW(..., "ACPI\AKAT0001", ..., INSTALLFLAG_FORCE)` を使って強制バインドします（`spacewar-woa` の `spacewar-apply.ps1` に内蔵済み）：

```powershell
powershell -ExecutionPolicy Bypass -File C:\spacewar-kit\spacewar-apply.ps1 `
  -Local -EpinephrineInf C:\Epinephrine\pkg\Epinephrine.inf
```

成功すると `ACPI\VEN_AKAT&DEV_0001&SUBSYS_IDP07325&REV_0118\0` が **`Epinephrine Adreno 642L`**（`Status=OK`）として動作します。

### 3.2 `epiumd_vk.dll` + `vulkan_freedreno.dll` の配置と権限付与

テスト署名済みの `epiumd_vk.dll` と `vulkan_freedreno.dll` を端末の `C:\Windows\System32\` に配置し、AppContainer（UWP）および LPAC（Edge 等）から読み込めるよう RX 権限を付与します：

```cmd
icacls C:\Windows\System32\epiumd_vk.dll /grant "*S-1-15-2-1:(RX)" "*S-1-15-2-2:(RX)"
icacls C:\Windows\System32\vulkan_freedreno.dll /grant "*S-1-15-2-1:(RX)" "*S-1-15-2-2:(RX)"
```

---

## 4. 動作モードと安全機構

| 動作モード | レジストリ設定（`EpiWddmMode` は `Services\Epinephrine`、その他は `Device Parameters`） | 内容 |
|---|---|---|
| 表示専用（安全フォールバック既定） | `EpiWddmMode=0` | 内蔵パネル正常表示、VSync、輝度制御 |
| **常時フル GPU WDDM（標準運用）** | `EpiWddmMode=3`, `EpiW4bFlip=2`, `EpiGpuAuto=1` | 2 ストライク自動降格付き永続 WDDM 2.2 ＋ コールドブート自動 GMU 起動 ＋ 非同期 60 Hz MDP ゼロコピー Flip |
| 試験用ワンショット（W-3c〜W-5a） | `EpiWddmMode=2`, `EpiWddmProfile=2`, `EpiGpuProbe=0xBFFFFE80`, `EpiGpuProbe2=...` | 1 回のみ実行しハードアクセス前に自動クリア |

- **UMD 設定（`C:\ProgramData\Epinephrine\umd.cfg`）**：
  ```ini
  [umd]
  Versions=4
  VkApps=dwm.exe,Taskmgr.exe,epid3d11demo.exe
  ```
  - 起動時の実 GPU プローブに失敗した場合、または実行中に `VK_ERROR_DEVICE_LOST` が起きた場合は自動で WARP（`d3d10warp.dll`）へ退避し、デスクトップを維持します。
  - `umd.cfg` を削除して DWM を再起動すればいつでも即座に WARP へ戻せます。
- **2 ストライク自動降格**：`EpiWddmMode=3` で 15 秒連続正常稼働できればストライクが 0 に戻り、2 回連続で起動失敗した場合は次回から安全に表示専用モード（`WddmMode=0`）へ自動降格します。
- **1 ブート 1 GMU 起動ルール（現行）**：コールド RSCC 前提のため、ライブドライバ更新等で GPU セッションを終了したあと再度 GPU を使う場合は 1 回コールドブート（`fastboot boot Mu-spacewar.img`）してください（Phase 4 `W-7` PEP0 連携で解消予定）。

---

## 5. ドライバ固有のトラブルシューティング

| 症状 | 原因と対処 |
|---|---|
| `pnputil` で入れたのに Basic Display のまま | Microsoft 署名 `display.inf` にランク負けしている。§3.1 の `INSTALLFLAG_FORCE`（`spacewar-apply.ps1 -Local -EpinephrineInf ...`）で強制バインドする |
| ライブ更新後に GPU が動かず WARP になる | 現行の「1 ブート 1 GMU 起動ルール」によりライブ更新で GPU セッションが閉じるため。`fastboot boot Mu-spacewar.img` で 1 回コールドブートする |
| UWP / Edge が `epiumd_vk.dll` を読み込めない | `System32` の 2 DLL への `S-1-15-2-1:(RX)` / `S-1-15-2-2:(RX)` 権限不足、またはテスト署名漏れ（§3.2 参照） |
| 電話のカーネルダンプをホスト PC の WinDbg / `kd.exe` で開くと PC が落ちる | ホスト側の既知事象。ダンプ解析は Python 等の読み取り専用スクリプトで行う |

OS 起動・Wi-Fi・Bluetooth・タッチ・ADSP 側のトラブルは [spacewar-woa/docs/known-issues.ja.md](https://github.com/frost-1256/spacewar-woa/blob/main/docs/known-issues.ja.md) を参照してください。
