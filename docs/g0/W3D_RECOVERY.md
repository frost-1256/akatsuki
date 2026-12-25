# W-3c-2 と W-3d（2026-12-21）

## v135 の軽量検査

WDDM mode 2、profile 2、Probe 0xBFFFFE80。Probe2 0x7FFFF では転送元と転送先の各ページ境界で分割した断片ごとに先頭と末尾を調べる。
0xFFFFF はジョブ全体の最初と最後の DWORD だけを調べる試験用の設定。中央だけの破損は検出できない。マップの事前検査、全転送先のキャッシュ無効化、失敗時の CPU 再実行は両モードで維持する。

| 実機で測定した項目 | v134 断片ごと | v135 ジョブ両端 |
|---|---:|---:|
| FILL / COPY | 14 / 4 | 14 / 4 |
| GPU 処理量 | 91,152 KiB | 91,152 KiB |
| W3cCacheUs | 281,883 | 184,882 |
| W3cSumUs | 573,051 | 232,702 |
| GPU 実行合計（µs） | 283,049 | 196,415 |
| 再実行 / 検査不一致 | 0 / 0 | 0 / 0 |
| PagingError | 0 | 1 |

各 1 回。W3cCacheUs は準備・キャッシュ操作・検査などの経過時間で、スレッドの CPU 消費時間とは異なる。34.4% 短縮したが、GPU 実行時間や他の処理量にも差がある。W3cSumUs と GPU 実行時間は重なるため加算しない。
v135 は停止時に 57/57 フェンス完了、リセット 0、KeepCx 0。VaWalkFail、VaMapFail、RunFailWhy は 0。PagingError の発生箇所は旧記録では特定できない。
v136 で追加した EpiDiag/WddmPagingErrorMask は [EPI_PAGING_FAULT](../../src/epinephrine/wddm/paging.inc) の列挙値に対応するビットを立てる。次回は端末再起動を挟んで両モードを再測定し、この値と WddmTrace を同時に保存する。

## v136 のタイムアウト処理

[reset.inc](../../src/epinephrine/wddm/reset.inc) を ResetEngine と ResetFromTimeout で共有する。
WddmResetState は 0 通常、1 停止中、2 RestartFromTimeout 待ち、3 停止未確認。診断の定期書き込みで短い遷移は見えない場合がある。

1. 受付を停止し、未着手のキューを破棄する。進行中の古い完了通知を抑制する。プリエンプションは DMA バッファ境界のみで、従来の EpiCapsX 0x02 の実験用宣言は無効化した。
2. GPU 所有スレッドに停止要求を送り、ワーカーが処理を抜けるまで最大 5 秒待つ。借用中のページは、従来の所有側の処理が参照終了を確認するまで解放しない。
3. 所有スレッドの終了を最大 5 秒待ち、残存フェンスを取り消す。停止未確認、KeepCx による隔離、残存フェンスがあれば成功を返さない。エンジン単位の失敗後はアダプター単位の試行を許す。
4. エンジン単位はその場で、アダプター単位は RestartFromTimeout で CPU 処理を再開する。GX / ZAP の同一ブート内での再初期化は行わない。

Microsoft の [ResetFromTimeout](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_resetfromtimeout) の契約上、アダプターの停止失敗は OS のバグチェックにつながり得る。[ResetEngine](https://learn.microsoft.com/en-us/windows-hardware/drivers/ddi/d3dkmddi/nc-d3dkmddi-dxgkddi_resetengine) も含めて、ハードウェアが応答しない場合の強制リセットと実機 TDR は未検証。

## 検証範囲

- [w3c_test.cxx](../../tools/smmu_test/w3c_test.cxx) に 16 通りの検査モードと破損位置の組み合わせを追加。[reset_test.cxx](../../tools/smmu_test/reset_test.cxx) は実装を直接読み込み、16 通りの停止と失敗を模擬する。並行実行や実際の割り込みには未対応。
- v136 の ARM64 Release はスタック検査 498 関数、最大 1,888 バイト。割り込み配置検査も合格。
- v136 の実機では GPU 試験を無効にした WDDM mode 2 で FILL 14 件、COPY 4 件。停止時点で 57/57 フェンス完了、PagingError、WddmPagingErrorMask、エンジンおよびアダプターのリセットは 0。表示専用に復帰した。CPU 経路単体の確認であり、障害からの遷移はホスト試験のみ。
## v137 実機での引き継ぎとページング調査

Probe2 0x17FFFF でページごとの検査を有効にし、正常な GPU ジョブ 8 件の完了後に停止を要求した。GPU のハングは発生させていない。ブート用ルートの復元と SMMU 切り離し後に CPU へ引き継ぎ、同じ WDDM セッションで残り 10 件を処理した。GPU 検査量は 40,512 KiB、再実行 0。停止後のデバイス状態は OK、WddmMode は 0。保存された WddmTrace の mode は停止前の 2 を示す。

|停止時の計数|v135|v137|
|---|---:|---:|
|ページングバッファ|57|57|
|PtUpdates（構築時）|210|210|
|PtEntries（実行時）|69,174|71,706|
|TlbFlushes（構築時）|49|49|
|PagingError|1|0|

v135 の endpoints と v137 の prestop の PtEntries は共に 69,171。前者だけ構築時の更新が 6 件、フラッシュが 2 件、処理バッファが 1 件多い。2,532 エントリ分の差は、更新用バッファの処理が途中で打ち切られた場合と整合する。v135 には失敗位置の記録がなく、因果関係は未確定。v137 以降で再発した場合は WddmPagingErrorMask と、最初の失敗を保存する 48 バイトの WddmFirstFault を回収する。解析には python tools/read_w3c.py --fault WddmFirstFault.bin を使う。

## v138・v139 の変更と再試験

- v137 では GPU 停止中の検査要求が 1 件取り消された（W2Attempts 20、W2Good 19）。v138 から切り離し前に W-2b と W-3c の受付を閉じる。次回は W2Disabled と未完了要求がともに 0 になるか確認する。
- v139 ではセグメント 0 の同じ VA に対し、レコードを出力しなかった構築呼び出しが CPU アドレスを上書きする経路を除いた。実データを書いた複数バッファが同じ VA で同時に提出待ちになる場合は依然として区別できない。
- paging_test.cxx で空の構築、範囲外、短いヘッダー、反復、テーブル境界を検査。v139 は ARM64 Release ビルド、テスト署名、ホスト試験まで完了。実機では新しい Windows 起動後に引き継ぎ、さらに別の起動で v135 の軽量検査を再試験する。同一ブート内の GX 再初期化は行わない。

## v139 実機結果（2026-12-21、デスクトップ起動済み）

v34 で起動し、oem195.inf を退避して oem196.inf (20.0.2.139) を導入。Probe2 0x17FFFF。ログはローカル build/v139/worker と build/v139/stop に保存。

- フェンス 20 の提出範囲 [62960,63904) の先頭で record_bounds（mask 0x10）。種別と長さが双方 0。構築履歴にも対応するヘッダーがない。v135 と停止時の PtUpdates 210、PtEntries 69,174、PagingError 1 が一致。空の構築による上書き防止だけでは解消しない。次回は VA 0 のバッファ切替と構築時の範囲、世代を記録し、同じオフセットが別のバッファに存在するか調べる。
- 3 件目の FILL（宛先 0x210000、8 MiB）がデータ処理中に 100,253 µs で STATUS_IO_TIMEOUT。リング位置 534、目標 579。ページングエラーとの因果は未確定。GPU 検証 2 件、CPU 再実行 1 件、以降 CPU 15 件。予定した 8 件後の正常停止には到達せず。W2Good 8/8、W2Disabled 0。OS のエンジン・アダプターリセットは共に 0。
- 終了時 57/57 フェンス完了、デバイス OK、表示専用に復帰。失敗したページング処理にも完了通知が出るため、件数一致だけで成功と判定しない。

## v140

### バッファ選択

v139 のフェンス 20 と同じ範囲 [62960,63904) を使ったホスト再現。A の同範囲にレコード、B の先頭に別のレコードを置き、64 KiB の両バッファを VA 0 で A、B の順に登録してから A の範囲を提出した。実装の EpiPagingVaFind は B を選んで種別 0、長さ 0。A だけの対照試験では A を選んだ。レコードの中身と登録順は仮定であり、実機の履歴は未確認。

- python tools/read_w3c.py --range WddmFirstRange.bin は最初の失敗時の提出情報を読む。selected_runs が 0、other_runs が正なら、別の CPU バッファに提出範囲全体と一致する連続した構築履歴があった。jobs、good、redo、cpu はエラー時点の処理数。
- 履歴は直近 128 レコードに限る。欠落や再利用があり得るため、候補のアドレスは参照しない。検索方法の変更は保留。

### GPU 期限

v139 の GpuWddmBlit でタイムアウト直後に Rptr、Wptr、Shadow が全て 579、Done が 1。期限判定時点までに到達したかは不明。100 ms はジョブ全体の制限で、変更していない。

- python tools/read_w3c.py --timing GpuWddmTiming.bin は直近ジョブのパケット数、最後の発行までの経過、最後と最長の処理時間、最長の発行間の空白、最終ポーリングのフェンスとポインタ一致を表示する。時刻には CPU 側の待機や割り込みも含む。ポインタ一致だけでは GPU アイドルを保証しない。
- ホストで先頭・後続パケットの停止と、各 60 ms の 2 パケットによる累積期限超過を区別できた。後者では期限判定時にポインタとフェンスが一致した。

### v140 実機結果（2026-12-21）

v34 一時起動、デスクトップ表示中。oem196.inf を退避して oem197.inf（20.0.2.140）を導入。Probe2 0x17FFFF。ログは build/v140/worker と build/v140/stop。停止後も FirstFault、FirstRange、Blit、Timing は試験中と同一。

- フェンス 20 の FirstFault は v139 と 48 バイト全て一致。提出時点の構築数は 61。範囲 [62960,63904) に selected_runs=0、other_runs=1。別バッファの構築番号 53 から始まる連続範囲が一致し、先頭は種別 2 の 48 バイトの PTE 更新。選択した側は種別、長さともに 0。VA 0 の同一キー上書きによる取り違えを強く支持する。履歴はバッファの有効期間を保証しない。誤った参照の修正は未実施。
- エラー時点で GPU は 2/2 成功。その後も 8/8 まで成功し、検査量 40,512 KiB、GPU 側最長 18,397 µs。第 8 ジョブは 32 パケット、最長 150 µs、最後のフェンスとポインタ一致。v139 のタイムアウトは再現せず、同じページングエラーだけではタイムアウトは必発ではない。
- ブート用ルート復元確認、停止原因 5、CPU 10 件、再実行 0。W2Good 17/17、W2Disabled 0。停止時 57/57 完了通知、PagingError 1、PtEntries 69,174、OS リセット 0。デバイス OK、WddmMode 0。

## v141

[実装](../../src/epinephrine/wddm/paging_store.inc) は構築したレコードをアダプターごとの非ページプールに保存する。8 スロット、各 64 KiB と 8 バイト単位の境界表で約 640 KiB を使用。元の CPU アドレスは識別にだけ使う。レコードに含まれるページテーブルの参照先自体は従来と同じ。

- 構築時に同じ GPU VA で異なる CPU バッファを区別し、未処理の領域には上書きしない。提出時に開始位置から末尾まで未提出のレコードが隙間なく一致する候補を探す。候補が 1 件のときだけ QueueLock 内で予約してキューに入れる。
- ワーカー完了時に範囲を解放。実行前のプリエンプションでは予約を解除して再提出を許す。リセット成功時はワーカー停止後に全スロットをクリアする。
- 同じ範囲に候補が複数あればエラーを返す。構築時の重複やスロット不足も失敗を返す。WddmPagingAmbiguous、WddmPagingRejected、WddmTrace の paging_va_miss で検出する。v141 から paging_va_records は保存したレコード数。
- [ホスト試験](../../tools/smmu_test/paging_test.cxx) はフェンス 20 の範囲と先頭 48 バイトを再現。後続のレコード境界は模擬値。再提出、消費済み範囲、同一範囲の競合、容量上限も検査。ARM64 Release は 503 関数、最大スタック 1,888 バイト。

### v141 実機結果（2026-12-21）

v34 で一時起動、デスクトップ表示中、Probe2 0x17FFFF。oem197.inf を退避して oem198.inf（20.0.2.141）を導入。ログは build/v141/worker と build/v141/stop。

|停止時|v140|v141|
|---|---:|---:|
|PagingError|1|0|
|PtUpdates|210|210|
|PtEntries|69,174|71,706|
|W2Good / Attempts|17/17|19/19|
|フェンス完了|57/57|57/57|

停止前も 69,171 から 71,703 へ増加。両時点で差は 2,532。保存 268 レコード、提出範囲の照合 57/57、候補重複・構築拒否ともに 0。GPU 8/8、最長 18,094 µs、ブート用ルート復元確認、CPU 10 件、再実行なし。表示専用に復帰しデバイス OK。実機は 1 回の計画停止試験。長時間負荷、実機での同一範囲の競合、v139 のタイムアウト原因は未確認。

## v142

- Probe2 0x37FFFF は 18 件成功後に停止。0x17FFFF は引き続き 8 件。いずれもページ境界ごとの検査、ジョブ全体 100 ms の期限、ルート復元と切り離しの条件は同じ。停止は GPU 側の成功件数を使うので、ワーカー側の verified、redo、verify_fail も確認する。
- python tools/read_w3c.py --samples GpuWddmSamples.bin で 18 件の種別、バイト数、ステータス、処理時間、パケット数、最長パケット時間、最長発行間隔、復元段階を読む。未発行分は除外。
- ホストでは同じリングで FILL 14 件と COPY 4 件を 64 周、計 1,152 件。模擬メモリで書き込み先の全 DWORD とジョブごとのルート復元を検査。実機の所要時間は模擬していない。
- 初回は v34、サインイン前、oem198.inf を退避して oem199.inf（20.0.2.142）を導入。GpuGmuStatus 5、GpuGmuNtStatus 0xC00000BB。EpiSmmuEnable の識別・設定レジスタ照合で書き込み前に停止。どの値が異なったかは未記録。GPU 処理 0 件。デバイスはコード 43 から表示専用へ復帰し OK。ログは build/v142/failed。

### v142 再試験（2026-12-21）

v34 で新たに起動し、同じ oem199.inf を使用。サインイン前で DWM は稼働、Explorer は未起動。SMMU の照合条件に変更なし。前回の初期化失敗は再現しなかった。実機ログは build/v142/worker と build/v142/stop。[ジョブ別 CSV](v142-samples.csv) は両時点で同一の GpuWddmSamples から抽出した。

|種別|成功|処理量 KiB|GPU 側合計 ms|GPU 側最長 ms|
|---|---:|---:|---:|---:|
|FILL|14/14|70,896|148.076|17.132|
|COPY|4/4|20,256|43.416|17.234|
|合計|18/18|91,152|191.492|17.234|

- 全件でルート復元確認、ページ境界のサンプル検査合格。CPU での FILL/COPY と再実行はともに 0。停止原因 5。ワーカー側の最長は 140.114 ms で、GPU ジョブ単位の 100 ms 期限とは計測範囲が異なる。
- 停止時のフェンスは GPU 割り込み 52 件、CPU 通知 5 件、合計 57/57。W2Good 47/47。PtEntries 71,706、提出範囲一致 57/57。ページングエラー、候補重複、構築拒否、OS リセットはいずれも 0。表示専用に復帰、デバイス OK。
- 実機で完走したのは 1 回。初回の SMMU 初期化失敗、v139 のタイムアウト原因、長時間稼働の安定性は未確認。

## v143

継続試験は既存の Probe2 0x7FFFF を使用。WDDM mode 2、profile 2、Probe 0xBFFFFE80。HandoffAfter は 0。18 件成功後も受付を継続し、ページ境界のサンプル検査と 100 ms のジョブ期限を維持する。比較用の 8 件、18 件の停止設定も残す。生存確認 6,000 回または 11 分に達すると原因 3 で停止。障害時の停止と通常のデバイス停止も有効。

- python tools/read_w3c.py --history GpuWddmHistory.bin は累積発行数と直近 18 件を順番に表示する。失敗分も発行数に含む。検査成功数は WddmTrace の verified を参照。
- python tools/read_w3c.py --session GpuSession.bin は稼働時間、GPU に発行した生存確認と完了数、フェンス逆行、停止原因を表示する。生存確認は FILL/COPY の件数に含めない。
- ホストで同一セッションの 37 件連続処理と、その後の通常停止および生存確認 6,000 回による上限停止を検査。別の模擬メモリ試験は 1,152 件。python tools/test_read_w3c.py で履歴の折り返しと不正レコードを検査。ARM64 ビルドとテスト署名完了。

### v143 実機結果（2026-12-21）

v34 一時起動、サインイン前。oem199.inf を退避し oem200.inf（20.0.2.143）を導入。[約 10 秒ごとの監視記録](v143-monitor.csv) と [ジョブ別の実測値](v143-samples.csv) を保存。生ログは build/v143 の worker、mid、late、limit、stop。

- 初期負荷は FILL 14 件、COPY 4 件、計 91,152 KiB。全件でページ境界のサンプル検査とブート用ルート復元に成功。GPU 側の最長 17.421 ms、合計 191.235 ms。CPU 再実行 0 件。
- 初期負荷後も生存確認が進み、約 340 秒時点で 54 件目のフェンス完了を観測。PtEntries は 69,171 から 71,703 に増加した。54 件とも GPU 割り込みで完了。追加の FILL/COPY はなく、19 件目以降の実機処理と継続的な高負荷は未検証。
- 660.261 秒で上限停止（原因 3、Checks 0x3F）。生存確認 5,926/5,926、リング折り返し 30 回、フェンス逆行 0。表示専用への復帰時の CPU 通知 3 件を含め 57/57 件完了。PtEntries 71,706。ページングエラー、範囲照合失敗、OS リセットは全て 0。デバイス OK、WddmMode 0。

## v144・v145 実機負荷試験（2026-12-25、サインイン後デスクトップ）

サインイン後デスクトップ環境での 19 件目以降の追加 FILL/COPY 負荷試験と、v142 初回の SMMU 初期化失敗（`0xC00000BB`）の切り分けに向けて以下を実装した。

- **SMMU 識別・設定レジスタ記録（v144）**：`EpiSmmuEnable` の書き込み前照合（IDR0 / IDR1 / IDR2 / IDR7 / sCR0）で 5 レジスタ全てを読み取って 32 バイトの `EPI_SMMU_ID_SNAPSHOT`（不一致ビットマスク付き）を保持し、`EpiDiag/GpuSmmuIdSnapshot` へ出力。解析は `python tools/read_w3c.py --smmu-id GpuSmmuIdSnapshot.bin`。
- **ページング負荷ツール（`epiprobe --stress`）**：[epiprobe.cpp](../../tools/epiprobe/epiprobe.cpp) に `--stress [count] [kib] [rounds] [--nolock] [--delay <ms>]` を追加。VidMem 領域へ CPU 可視アロケーションを作成し、`MakeResident` / `Lock2` / ページ書込照合 / `Evict` で追加の `VIRTUAL_FILL` と `VIRTUAL_TRANSFER` を誘発する。
- **ページテーブル walk キャッシュと SysMem バッチマップ（v145）**：[paging.inc](../../src/epinephrine/wddm/paging.inc) の 4 KB 単位の `MmMapLockedPagesSpecifyCache` / `MmUnmapLockedPages`（全コア TLB shootdown IPI）を削減するため、階層ごとのページテーブルキャッシュ `PtCache[3]`（`EpiWddmRunPaging` 終了時と停止時に必ず解放）と最大 64 ページ（256 KiB）一括マップを導入。ARM64 Release（`20.0.2.145`）はスタック検査 509 関数・最大 1,888 バイト、IRQ 配置検査、ホスト試験全 7 スイートおよび `test_read_w3c.py` に合格。

### 実測結果（v144 → v145）

v34 一時起動・サインイン済みデスクトップ（`Desktop=True`、`DwmPid` 無傷）、WDDM mode 2、profile 2、Probe 0xBFFFFE80、Probe2 0x7FFFF。生ログは `build/v144/worker` と `build/v145/{worker,stage_a,stage_b}`、直近 18 件の折り返し履歴は [v145-history.csv](v145-history.csv) に保存。

| 段階 | 累計 GPU FILL/COPY | 処理量 KiB | Blit 数 | 割り込みフェンス | W-2b ルート切替 | リング折り返し | エラー / 再実行 |
|---|---:|---:|---:|---:|---:|---:|---:|
| v144 `worker`（初期） | 18/18（14 / 4） | 91,152 | 1,431 | 54/54 | 49/49 | 17 | 0 / 0 |
| v145 `worker`（初期） | 18/18（14 / 4） | 91,152 | 1,431 | 55/55 | 49/49 | 17 | 0 / 0 |
| v145 `stage_a`（`24×2MiB --nolock --delay 25`） | 66/66（38 / 28） | 189,456 | 2,967 | 110/110 | 169/169 | 38 | 0 / 0 |
| v145 `stage_b`（`32×4MiB×2 --nolock --delay 20`） | **194/194（70 / 124）** | **713,744** | **11,159** | **295/295** | **521/521** | **148** | **0 / 0** |

- **IPI 削減による高速化**：初期 18 件の CPU 側キャッシュ・検査時間 `W3cCacheUs` が v144 の **228,805 µs → v145 の 105,685 µs（54% 短縮）** に改善。CPU-WDDM モードの `40×4MiB` Round 1 も 1,062 ms → 719 ms（32% 短縮）。
- **SMMU ID 実測**：v144・v145 とも `GpuSmmuIdSnapshot` で `IDR0=0x4C017E06`, `IDR1=0x30000007`, `IDR2=0x00005511`, `IDR7=0x00000024`, `sCR0=0x002C0406`, `mismatch_mask=0x00` を取得。
- **19 件目以降の連続処理と履歴折り返し**：`stage_b` 時点で累計 **194/194 件（697 MiB）**、PTE 更新 **604,183 エントリ**、提出範囲照合 **295/295 件**、生存確認 **850/850 回**。18 枠リング履歴は 10 周以上折り返し（job #177〜#194、4 MiB COPY 約 8.8 ms、全件 `stage=3`）、ページ境界サンプル検査不一致・再実行・ページングエラー・OS リセットはいずれも 0 件。
- **ユーザーモード往復データ検証と復帰**：続けて実行した Step C（`epiprobe --stress 8 1024 2 --delay 60`）で **4,096 ページの往復読み戻し一致（`errors=0`）** を確認し、`pnputil /restart-device` による表示専用モード復帰（`Device restarted successfully.`）まで完了。
- **spacewar 持病の観測**：`D3DKMTLock2` / `Unlock2` を無間隔で連続実行した `40×4MiB×2`（GPU オフの CPU-WDDM モードでも同様に再現）や、表示専用復帰直後の待機中に、WoA 本線からの持病である `CLOCK_WATCHDOG_TIMEOUT`（0x101、プロセッサ間ランデブー凍結）を観測。GPU 側ハードウェア障害ではなく、次起動時はワンショット解除により自動で表示専用モード（`WddmMode=0`、デバイス OK）へ復帰した。

## v146（W-4a）実機試験（2026-12-25、8 コア全開・GPU 2D-blit スキャンアウト）

### 実装と前提（0x101 UEFI 修正）

- **W-4a GPU 2D-blit スキャンアウト（v146 / `20.0.2.146`）**：[epi_w4a.hxx](../../src/epinephrine/epi_w4a.hxx)・[epi_w4a_owner.inc](../../src/epinephrine/epi_w4a_owner.inc)・[epi_w4a_worker.inc](../../src/epinephrine/epi_w4a_worker.inc) を追加。起動時に `VidMem`（128 MiB）を SMMU ブートルート（ASID1）へ `EPI_W4A_VIDMEM_IOVA`（`0x80000000`）で読み取り専用マップし、`EpiGpuProbe2=0x47FFFF`（`EPI_GMU_PROBE2_W4A`）指定時に WDDM スキャンアウト要求を CPU `memcpy` ではなく Adreno 2D-blit（`0x80000000 + offset` → UEFI FB `0x72000000` / `PA 0xE1000000`）で実行・サンプルピクセル照合する。ARM64 Release はスタック検査 518 関数・最大 1,920 バイト、IRQ 配置検査、ホスト C++ 8 スイートおよび `test_read_w3c.py` に合格。
- **BugCheck 0x101 ランデブーデッドロックの根本修正（Mu-Silicium UEFI）**：オフラインダンプ解析・Unicorn 実メモリエミュレーション・QEMU 11.2 GICv3 ベアメタル再現により、Mu-Silicium の `QcomPkg/Library/ErrataPatchesLib/ShellCode.h`（`HAS_GIC_V3_WITHOUT_IRM_FLAG_SUPPORT_ERRATA = 1`）が `nt!HalpGic3RequestInterrupt+0xEC` へ注入する IRM=1 スタブで callee-saved レジスタ `x20/x21/x22` を退避せず破壊し、`nt!HalpInterruptSendIpi` の `w21`（IRQ 解除フラグ）が 0 になって `msr daifclr, #2` がスキップされるバグを特定。`x22/x20/w21 → x11/x12/w13` へ変更した UEFI（`frost-1256/Mu-Silicium` ブランチ `test/v34b-akat-irm-fix` コミット `200bed8`）で、従来の 100% 0x101 再現条件（`--stress 40 4096 2`、`40 4096 4`、`48 4096 4`、いずれも `nolock=0`・`delay=0`、計 335,872 ページ ≒ 1.31 GiB）を 4 コア実機でエラー 0・フリーズ 0 で通過したことを確認後、`numproc` を削除して 8 コア全開で v146 本試験を実施。

### 実測結果（v146、8 コア全開・サインイン済みデスクトップ）

条件：`test/v34b-akat-irm-fix` UEFI 一時起動、`LogicalProcessors=8`、サインイン済みデスクトップ、WDDM mode 2、profile 2、Probe `0xBFFFFE80`、Probe2 `0x47FFFF`。同一 GPU セッション内でライブデスクトップの W-4a スキャンアウト稼働中に `epiprobe --stress 40 4096 2` と `--stress 48 4096 4`（いずれも `Lock2` 有効・`delay=0 ms`）を連続実行し、`pnputil /restart-device` で表示専用モードへ復帰。生ログは `build/v146/{w4a_stage1,w4a_stage2,w4a_stop}` に保存。

| 項目 | 実測値 |
|---|---:|
| **W-4a GPU スキャンアウト（VidMem → UEFI FB）** | **38 / 38 フレーム**（6,042 blit ≒ 394 MB、平均 9.43 ms / 最大 20.43 ms） |
| W-4a 照合失敗 / CPU フォールバック / リドゥ / 無効化 | **0 / 0 / 0 / 0** |
| **W-3c GPU Paging FILL + COPY** | **594 / 594 件**（FILL 102 件 431,344 KiB ＋ COPY 492 件 2,019,104 KiB ＝ **2,450,448 KiB ≒ 2.34 GiB**） |
| W-3c GPU 2D-blit / 照合失敗 / ページングエラー | **38,295 回** / **0** / **0** |
| GPU 割り込みフェンス完了 / 最大同時処理 | **1,109 / 1,109 件** / **8 件**（フォールバック 0） |
| SMMU ルート切替（W-2b） / PTE 更新 | **1,690 / 1,690 回** / **2,250,778 エントリ**（`pte_bad=0`） |
| リング折り返し / GPU 生存確認 / 稼働時間 | **600 回** / **1,016 / 1,016 回** / **130.7 秒** |
| ユーザーモード `Lock2` 往復照合（`delay=0`） | **204,800 ページ（800 MiB）全件一致・エラー 0** |
| BugCheck 0x101 / OS リセット / TDR | **0 / 0 / 0** |
| 表示専用復帰（`w4a_stop`） | `WddmMode=0`, `Session=2`, `GmuStatus/GmuNt/Fault/RsccRestore/ClockRestore = すべて 0` |

## v147・v148（W-4b）実機試験（2026-12-25、ハードウェア MDP VIG0 ゼロコピー Flip）

### W-4b-0（v147）実機調査：VIG0 と Apps SMMU の実測

- [epi_hw.cxx](../../src/epinephrine/epi_hw.cxx) に `vig0`（`MDSS + 0x05000`, `0x1F8`）ダンプとワンショットの `EpiAppsSmmuSnap`（Apps SMMU `0x15000000` の GR0 + 一致した MDP CB ページの読み取り専用スナップショット）を追加し、[read_w3c.py](../../tools/read_w3c.py) に `--apps-smmu` を追加。
- 実機観測（`build/v147/w4b0`）の結果：
  - `Apps SMMU`（`0x15000000`）：`sCR0=0x00200402`（`CLIENTPD=0`, `USFCFG=1`）、`IDR0=0x4C017E4B`（75 SMR）、`IDR1=0x6000003D`（61 CB, 4 KB ページ）、`sGFSR=0x00000000`。
  - `SMR[4]=0x84020900`（`SID=0x0900`, `MASK=0x0402` → MDP SID `0x0900/0x0902/0x0D00/0x0D02` に一致）が `S2CR[4]=0x00000004`（`CB4`）へルーティング。
  - **`CB4`（`0x15084000`）は `SCTLR=0x000000E0`（`M=0` = Stage-1 無効＝物理バイパス）**、`TTBR0=0`、`TCR=0`。`qcdxkm` 非稼働時は MDP がそのまま物理アドレスを直接スキャンアウトできることを確認。
  - `VIG0`（`0x0AE05000`）：`SRC_SIZE=0x09600438`（1080×2400）、`YSTRIDE0=0x000010E0`（4320）、`SRC0_ADDR=0xE1000000`、`SRC_FORMAT=0x000237FF`、`CTL_0+0xFC=0x00010000`（`BIT(16)=VIG0`）、`INTF_1+0x2B4=0x80000001`（`AUTOREFRESH ON`）。

### W-4b（v148 / `20.0.2.148`）実装と実測結果

- [epi_w4b.hxx](../../src/epinephrine/epi_w4b.hxx)・[epi_w4b.inc](../../src/epinephrine/epi_w4b.inc) を追加し、[lifecycle.inc](../../src/epinephrine/wddm/lifecycle.inc) で 128 MiB 連続 VidMem を 4 GiB 未満（`PreferLow4G`）に優先確保するよう拡張（`VIG0_SSPP_SRC0_ADDR` が 32 ビットのため）。ワンショット `EpiW4bFlip=1` 指定時に [scanout_worker.inc](../../src/epinephrine/wddm/scanout_worker.inc) がハードウェア `VIG0` ゼロコピー Flip（`VIG0+0x14` 書込 → `CTL_0_FLUSH` `BIT(16)` → フラッシュクリア＋次フレーム完了待ち）を実行し、停止時およびフォールバック時は必ず `0xE1000000` へリストアして 2 VSync 確認後（失敗時は `SafeToFreeVidMem=FALSE` で VidMem を隔離）に解放する。
- ホスト試験：[w4b_test.cxx](../../tools/smmu_test/w4b_test.cxx) を含む C++ 全 9 スイート・`python tools/test_read_w3c.py` 6 件すべて PASS。ARM64 Release（`20.0.2.148`）はスタック検査 533 関数・最大 1,920 バイト、IRQ 配置検査 PASS。
- **実機試験結果**（`test/v34b-akat-irm-fix` UEFI、8 コア、サインイン済みデスクトップ、`EpiWddmMode=2`, `EpiW4bFlip=1`、ログ `build/v148/{w4b_live,w4b_stop}`）：

| 項目 | 実測値 |
|---|---:|
| 4 GiB 未満 連続 VidMem 確保 | **`0xF6B80000`**（128 MiB、初回試行で確保成功） |
| 事前条件チェック（`precond_mask`） | **`0x00`**（全条件クリア） |
| ハードウェア MDP `VIG0` Flip | **16 / 16 回成功**（タイムアウト **0**） |
| 最終スキャンアウト物理アドレス | **`0xF9310000`**（VidMem 内サーフェスへ直接切替） |
| Flip 所要時間（次 VSync 確認含む） | 平均 **23,552 µs**（最大 **31,413 µs**） |
| 並列 `epiprobe --stress 24 4096 2`（`Lock2`） | **32,768 ページ PASS**（500 ms・エラー 0） |
| 目視表示確認 | チラつき・表示崩れなし（正常表示） |
| 終了時リストア（`w4b_stop`） | `state=closed`, **`restores=1 / restore_ok=1`**, `VIG0+0x14=0xE1000000` |
| Apps SMMU フォールト（`sGFSR`） | **`0x00000000`**（0 件） |

## v149・v150（W-5a）実機試験（2026-12-25、ユーザーモード PM4 IB1 実行）

### 実装と ARM64 キャッシュ整合化

- **KMD ユーザーモード PM4 IB1 実行エンジン（v149）**：[epi_w5.hxx](../../src/epinephrine/epi_w5.hxx)・[epi_w5_worker.inc](../../src/epinephrine/epi_w5_worker.inc)・[epi_w5_owner.inc](../../src/epinephrine/epi_w5_owner.inc) を追加し、`EpiGpuProbe2=0x87FFFF`（`EPI_GMU_PROBE2_W5_IB`）指定時に非ページング `SubmitCommandVirtual` の `DmaBufferVirtualAddress`（最大 64 KiB）を Adreno 642L 上で実行する経路を実装した。
  - WDDM ワーカー側で IB1 全ページの GpuMmu マップ存在確認と CPU キャッシュクリーンを行ったうえで GPU 所有スレッドへ委譲し、所有スレッドは `CP_SMMU_TABLE_UPDATE`（プロセス L1 ルート / ASID2）→ **`CP_SET_PROTECTED_MODE(1)` → `CP_INDIRECT_BUFFER(IbVa, IbDwords)` → `CP_SET_PROTECTED_MODE(0)`** → `PC_CCU_FLUSH_COLOR_TS` + `CACHE_FLUSH_TS` → ブートルート復帰・照合（`stage=3`）の順に実行する。
  - `CP_PROTECT_STATUS`（`cp+0x24`）非ゼロ時は即 `STATUS_ACCESS_VIOLATION` で停止し、ワーカー側はフェイルクローズ（`Disabled=1`）となる。診断レコードは `EpiDiag/GpuWddmRender`（96 B）と `WddmRenderGpu`（32 B）、解析は `python tools/read_w3c.py --render` / `--render-worker`。
- **ユーザーモード検証ツール（`epiprobe --pm4`）**：[epiprobe.cpp](../../tools/epiprobe/epiprobe.cpp) に `--pm4 [rounds] [kib]` を追加。仮想 3D コンテキスト・モニタードフェンスを作成し、`cmdbuf`/`dst`/`src` を `D3DKMTMapGpuVirtualAddress` でプロセス GPU VA へマップしたうえで、ユーザー空間から A6xx 2D-blit `FILL` / `COPY` の PM4 を組んで `D3DKMTSubmitCommand` で投入し、全 DWORD を読み戻し照合する。
- **VidMem `MmWriteCombined` 化（v150 / `20.0.2.150`）**：v149 初回試験では 16 本すべてがハードウェア保護違反なく完走した（Round 1/2 FILL と Round 7 COPY はエラー 0）一方、`MmCached` VidMem 上の `Lock2` マップと Non-Cacheable な Adreno SMMU 間で 64 B キャッシュライン単位の遅延書き戻しを観測。v150 で [lifecycle.inc](../../src/epinephrine/wddm/lifecycle.inc) の VidMem 確保を `MmWriteCombined`、[adapter.inc](../../src/epinephrine/wddm/adapter.inc) の Segment 2 を `CacheCoherent=FALSE` に統一して解消した。
- ホスト試験：[w5_test.cxx](../../tools/smmu_test/w5_test.cxx) を含む C++ 全 10 スイートおよび `python tools/test_read_w3c.py` 7 件すべて PASS。ARM64 Release（`20.0.2.150`）はスタック検査 540 関数・最大 1,920 バイト、IRQ 配置検査 PASS。

### 実測結果（v150、8 コア全開・サインイン済みデスクトップ）

条件：`test/v34b-akat-irm-fix` UEFI 一時起動、`LogicalProcessors=8`、WDDM mode 2、profile 2、Probe `0xBFFFFE80`、Probe2 `0x87FFFF`、`EpiW4bFlip=0`。ログは `build/v150/{w5a_live,w5a_stop}` に保存。

| 項目 | 実測値 |
|---|---:|
| ユーザーモード PM4 IB1 実行（`epiprobe --pm4 8 256`） | **16 / 16 件成功**（FILL 8 本・COPY 8 本、計 **2,496 PM4 DWORD**） |
| 読み戻し検証（256 KiB × 8 ラウンド × FILL/COPY） | **FILL 524,288 DW ＋ COPY 524,288 DW ＝ エラー 0**（`PM4_EXIT=0`） |
| GPU 実行時間（TTBR0 切替・フラッシュ・復帰込み） | **平均 203 µs**（最大 **577 µs**、合計 3,248 µs） |
| 保護違反 / CP HW フォールト / IB 残数 / SMMU フォールト | **`0x00000000` / `0x00000000` / `0` / 0 件** |
| ワーカー統計（`WddmRenderGpu`） | `jobs=16`, `good=16`, `failed=0`, `skipped=0`, `map_fail=0`, `disabled=0` |
| GPU セッション終了（`GpuSession`） | `state=2`, `cause=1`, `reason=0`, `checks=0x3F`, `keep_cx=0`, `beats=115/115` |
| 表示専用復帰（`w5a_stop`） | `WddmMode=0`, `GpuGmuStatus=0`, `GpuGmuNtStatus=0`, `POST_STOP_PNP=OK` |

## v151（W-5b）実機試験（2026-12-25、Direct3D 11 UMD GPU 実行）

### 実装概要

- **UMD PM4 ビルダー**：[epi_umd_pm4.hxx](../../src/epinephrine/umd/epi_umd_pm4.hxx) を新設し、W-5a 実機確認済みの A6xx 2D-blit（R32_UINT 1D スキャンライン）PM4 パケット生成を独立ヘッダ化。[umd_pm4_test.cxx](../../tools/smmu_test/umd_pm4_test.cxx) を追加し、ホスト C++ テスト全 11 スイート・Python テスト 7 件すべて PASS。
- **WDDM 2.0 UMD GPU 化**：[epiumd.cpp](../../src/epinephrine/umd/epiumd.cpp)・[epiumd_dev20.inc](../../src/epinephrine/umd/epiumd_dev20.inc) に `umd.cfg` の `GpuRender=1` オプトインを追加。`CreateDevice` 時に 64 KiB PM4 コマンドバッファ・モニタードフェンス・GPU VA マップを初期化し、RenderTarget / SRV / Staging リソースへ GPU VA を割り当てて、`ClearRenderTargetView` / `ResourceCopy` / `ResourceCopyRegion` をバッチ化した PM4 IB1 として `pfnSubmitCommandCb` で投入、`Map` / `Present` / `UpdateSubresourceUP` / `DestroyResource` 時にモニタードフェンスで同期する。
- **Direct3D 11 実機検証コマンド（`epiprobe --d3d11-gpu`）**：[epiprobe.cpp](../../tools/epiprobe/epiprobe.cpp) に標準 `D3D11CreateDevice` 経由で `ClearRenderTargetView` ×2 ＋ `CopySubresourceRegion`（128×96 部分矩形）＋ `CopyResource` ＋ `Map` 読み戻しを全数照合するモードを追加。ARM64 Release（`20.0.2.151`）はスタック検査 540 関数・最大 1,920 バイト、IRQ 配置検査 PASS。

### 実測結果（v151、8 コア全開・サインイン済みデスクトップ）

条件：`test/v34b-akat-irm-fix` UEFI 一時起動、`LogicalProcessors=8`、WDDM mode 2、profile 2、Probe `0xBFFFFE80`、Probe2 `0x87FFFF`、`umd.cfg` `Versions=3`, `GpuRender=1`。ログは `build/v151/{w5b_live,w5b_stop}` に保存。

| 項目 | 実測値 |
|---|---:|
| Direct3D 11 デバイス作成 | `Epinephrine Display (Akatsuki)`、`Feature Level 11_1 (0xB100)`、128 MiB |
| 読み戻し検証（`epiprobe --d3d11-gpu 8`） | **524,288 / 524,288 ピクセル一致・エラー 0**（`D3D11_GPU_EXIT=0`） |
| UMD 統計（`umd.log`） | `GpuRender READY (cmdVa=0x11000)` / **`submits=8, clears=16, copies=16`** |
| KMD / Adreno 642L 実行（`GpuWddmRender`） | **8 / 8 IB1 成功**・計 **37,376 PM4 DWORD**（4,672 DW/フレーム） |
| GPU 実行時間（1 D3D11 フレームあたり） | **平均 514 µs**（最大 **529 µs**、合計 4,115 µs） |
| 保護違反 / CP HW フォールト / IB 残数 / PagingError | **`0x00000000` / `0x00000000` / `0` / 0 件** |
| 表示専用復帰（`w5b_stop`） | `WddmMode=0`, `GpuSession state=2`, `checks=0x3F`, `beats=238/238`, `POST_STOP_PNP=OK` |

## v152（W-6a）実機試験（2026-12-25、Direct3D 11 初 3D 三角形描画）

### 実装概要

- **A6xx 3D パイプライン PM4 ビルダー**：[epi_umd_pm4.hxx](../../src/epinephrine/umd/epi_umd_pm4.hxx) に `EpiUmdPm4RegN` と `EpiUmdPm4EmitTri3d` を追加。G-5b / R-1 / V-1 で Adreno 642L 実機確認済みの sysmem 3D パイプライン（VFD 1 ストリーム 32 B/頂点 → `ir3` VS `nop; end` → VPC/PC/GRAS 重心補間 → `ir3` FS `(rpt3)bary.f (ei)r1.x, (r)0, r0.x; (rpt5)nop; end` → RB MRT0 `FMT6_8_8_8_8_UNORM` → `PC_CCU_FLUSH_COLOR_TS` + `CACHE_INVALIDATE`）を 1 本のユーザーモード保護 IB1 として生成する。[umd_pm4_test.cxx](../../tools/smmu_test/umd_pm4_test.cxx) で全 PKT4/PKT7 奇数パリティと `CP_PROTECT_REG` 41 範囲すべてとの非衝突（0 件）をホスト検証済み。
- **WDDM 2.0 UMD 3D ステート＆`Draw`**：[epiumd.cpp](../../src/epinephrine/umd/epiumd.cpp)・[epiumd_dev20.inc](../../src/epinephrine/umd/epiumd_dev20.inc) に `umd.cfg` の `Gpu3d=1` オプトインを追加。4 KiB GPU ステージング領域（VS 128 B / FS 128 B / CCU flush スクラッチ / 頂点バッファ）を確保し、`SetRenderTargets` / `SetViewports` / `SetScissorRects` / `IaSetTopology` / `IaSetVertexBuffers` / `Draw` を実装。`Draw` 時に D3D11 NDC 頂点をビューポート変換（および BGRA8 チャネル入替）して 3D PM4（331 DWORD）を発行し、同一 IB1 内で `ClearRenderTargetView` → `Draw` → `CopyResource` をバッチ実行する。
- **Direct3D 11 実 3D 検証コマンド（`epiprobe --d3d11-tri`）**：[epiprobe.cpp](../../tools/epiprobe/epiprobe.cpp) に `fxc.exe`（`vs_4_0` / `ps_4_0`）でコンパイルした実 DXBC シェーダーを埋め込み、`CreateVertexShader` / `CreatePixelShader` / `CreateInputLayout` / `CreateBuffer(VB)` / `OMSetRenderTargets` / `RSSetViewports` / `Draw(3, 0)` / `CopyResource` / `Map` で RGB 補間三角形とクリア背景をピクセル単位照合するモードを追加。ARM64 Release（`20.0.2.152`）はスタック検査 540 関数・最大 1,920 バイト、IRQ 配置検査 PASS。

### 実測結果（v152、8 コア全開・サインイン済みデスクトップ）

条件：`test/v34b-akat-irm-fix` UEFI 一時起動、`LogicalProcessors=8`、WDDM mode 2、profile 2、Probe `0xBFFFFE80`、Probe2 `0x87FFFF`、`umd.cfg` `Versions=3`, `GpuRender=1`, `Gpu3d=1`。ログは `build/v152/{w6a_live,w6a_stop}` に保存。

| 項目 | 実測値 |
|---|---:|
| Direct3D 11 デバイス作成 | `Epinephrine Display (Akatsuki)`、`Feature Level 11_1 (0xB100)`、128 MiB |
| 3D 三角形検証（`epiprobe --d3d11-tri 4`） | **内部 64,800/64,800 ピクセル一致（`maxErr(B,G,R)=(0,0,0)`）・背景 178,912/178,912 一致**（`D3D11_TRI_EXIT=0`） |
| 実測サンプル画素（BGRA8） | 重心 `(128,160)=0xFF545556` / 上赤 `0xFFF40506` / 左下緑 `0xFF07ED0A` / 右下青 `0xFF0709EF` / 背景 `0xFF102030` |
| UMD 統計（`umd.log`） | `Gpu3d READY (va=0x21000)` / **`submits=4, clears=4, copies=4, draws=4`**（3D 描画 = 331 DW/回） |
| 2D 回帰検証（`epiprobe --d3d11-gpu 4`） | **262,144 / 262,144 ピクセル一致・エラー 0**（`D3D11_GPU_EXIT=0`） |
| KMD / Adreno 642L 実行（`GpuWddmRender`） | live **16/16 IB1（平均 357 µs）** / stop **31/31 IB1 成功**・計 **131,098 PM4 DWORD**（平均 573 µs） |
| 保護違反 / CP HW フォールト / IB 残数 | **`0x00000000` / `0x00000000` / `0`**（ハードウェア保護モード下で全 3D レジスタ違反 0） |
| 表示専用復帰（`w6a_stop`） | `WddmMode=0`, `umd.cfg` 復元済み（`GpuRender=0, Gpu3d=0`）, `POST_STOP_PNP=OK` |

## M2 / W-6b-1 Mesa Turnip Vulkan 1.3 実機試験（2026-12-25、SPIR-V → NIR → `ir3`）

### 実装概要

- **Turnip Epinephrine バックエンド**：[tu_knl_epinephrine.cc](../../src/turnip/tu_knl_epinephrine.cc) を新設し、上流 Mesa Turnip（`27.0.0-devel`, base `80b500ce96678ba025c26a8e80e5eef0956897f2`）を標準 Windows WDDM 2.0+ `D3DKMT*`（`gdi32.dll`）へ直結。Adreno A6xx の 2 段 IB 制約（`RB0 → IB1 → IB2`）に合わせ、各 `tu_cs_entry` をトップレベル IB1 として `D3DKMTSubmitCommand` で投入する。メモリは Write-Combined VidMem（`D3DKMTCreateAllocation2` + `MakeResident` + `MapGpuVirtualAddress` + `Lock2`）、同期は `D3DDDI_MONITORED_FENCE` ベースの binary / timeline `vk_sync`。
- **Windows ARM64 移植パッチ**：[mesa-win-arm64-epinephrine.patch](../../src/turnip/patches/mesa-win-arm64-epinephrine.patch) により、`clang-cl` + `lld-link`（`aarch64-pc-windows-msvc`、`-Dllvm=disabled`、静的 `zlib`＋`/MT`）で `vulkan_freedreno.dll`（8.44 MB、依存は `GDI32.dll` / `KERNEL32.dll` / `api-ms-win-core-synch-l1-2-0.dll` のみ）をビルド。初回実機試験で検出した Windows ARM64 EL0 の `mrs ctr_el0` / `dc cvac` 特権トラップ（`0xC000001D`）を `src/util/cache_ops_aarch64.c` の `_WIN32` 分岐（64 B 粒度＋`dsb sy`）で解消。
- **独立 Vulkan 1.3 試験ツール**：[epivkprobe](../../tools/epivkprobe/epivkprobe.cpp) が `vulkan_freedreno.dll` を直接ロードし、`glslangValidator` でコンパイルした GLSL 450 RGB 三角形 SPIR-V（`tri.vert` / `tri.frag`）を実機上で NIR → `ir3` コンパイルし、`VkRenderPass` クリア → `vkCmdDraw(3)` → `vkCmdCopyImageToBuffer` で全 65,536 画素を検証・PNG 出力する。

### 実測結果（v152 KMD、8 コア全開・サインイン済みデスクトップ）

条件：`test/v34b-akat-irm-fix` UEFI 一時起動、`LogicalProcessors=8`、`Epinephrine.sys` v152（WDDM mode 2、profile 2、Probe `0xBFFFFE80`、Probe2 `0x87FFFF`、`umd.cfg` `GpuRender=0, Gpu3d=0`）。出力画像は [tri_sysmem.png](../m2/tri_sysmem.png) / [tri_gmem.png](../m2/tri_gmem.png) に保存。

| 項目 | 実測値 |
|---|---:|
| Vulkan ICD 認識 | `Turnip Adreno 7c+ Gen 3` / **Vulkan 1.3.370**（`vendor=0x5143`, `device=0x6030500`, 128 MiB） |
| 実機シェーダコンパイル | `vkCreateGraphicsPipelines: OK!`（SPIR-V → NIR → `ir3`） |
| `TU_DEBUG=sysmem`（2 周） | **内部 7,200/7,200・背景 56,288/56,288 完全一致** `maxErr(B,G,R)=(0,0,0)`（`0.69〜0.73 ms`/周） |
| デフォルト自動モード（2 周） | **内部 7,200/7,200・背景 56,288/56,288 完全一致** `maxErr(B,G,R)=(0,0,0)`（`0.63〜1.07 ms`/周） |
| KMD / Adreno 642L 実行（`GpuWddmRender`） | **4 / 4 IB1 成功**（251 DW/IB1、計 **1,004 PM4 DWORD**、GPU 実働最大 **174 µs**） |
| 保護違反 / CP HW フォールト / IB 残数 | **`0x00000000` / `0x00000000` / `0`**（`WddmRenderGpu`: `jobs=4, good=4, fail=0, skipped=0`） |
| 表示専用復帰 | `WddmMode=0`, `GpuSessionState=2`, `POST_STOP_PNP=OK` |

## M3 DXVK v3.2.1 Direct3D 11 → Turnip 実機試験（2026-12-25）

### 実装概要

- **Win32 WSI + 公式 Vulkan Loader**：[mesa-win-arm64-epinephrine.patch](../../src/turnip/patches/mesa-win-arm64-epinephrine.patch) で `VK_KHR_surface` / `VK_KHR_win32_surface` / `VK_KHR_swapchain`（`wsi_common_win32` の `sw_device = true` GDI ブリット経路、DXGI/DComp 非依存）を有効化し、[tu_knl_epinephrine.cc](../../src/turnip/tu_knl_epinephrine.cc) の `VK_SYNC_WAIT_PENDING` 処理も修正。公式 LunarG Windows ARM64 `vulkan-1.dll`（1.4.370.0）＋ `epinephrine_icd.arm64.json` 登録により、標準 `vulkaninfo --summary` で `Turnip Adreno 7c+ Gen 3` を自動検出。
- **DXVK v3.2.1 ARM64**：上流 `doitsujin/dxvk` `v3.2.1` に Adreno A6xx 向け 1 行パッチ（[dxvk-v3.2.1-adreno-a6xx.patch](../../src/dxvk/patches/dxvk-v3.2.1-adreno-a6xx.patch)：`storageBuffer8BitAccess` を任意化）を適用し、`clang-cl` + `lld-link` + `meson` で `d3d11.dll`（5.22 MB）と `dxgi.dll`（1.07 MB）をクロスビルド。
- **3D 検証デモ**：[epivkprobe](../../tools/epivkprobe/epivkprobe.cpp) に `--window`（回転 RGB 三角形 WSI）を追加し、新たに [epid3d11demo](../../tools/epid3d11demo/epid3d11demo.cpp)（実 `fxc.exe` `vs_4_0` / `ps_4_0` DXBC、動的 MVP 定数バッファ、`D24_UNORM_S8_UINT` 深度バッファ付き 6 色 3D キューブ）を作成。

### 実測結果（8 コア全開・サインイン済みデスクトップ・Session 1）

| 項目 | 実測値 |
|---|---:|
| 強制 GMEM（`TU_DEBUG=gmem`、`epivkprobe` 2 周） | **内部 7,200/7,200・背景 56,288/56,288 完全一致** `maxErr=(0,0,0)`（295 DW/IB1、平均 175 µs） |
| Turnip Win32 WSI 回転三角（`epivkprobe --window 1000 --size 720`） | **1,000 / 1,000 フレーム（5.13 秒、194.9 FPS）**、2,000/2,000 IB1、エラー 0 |
| DXVK D3D11 回転 3D キューブ（`epid3d11demo --frames 800 --size 640`, `DXVK_HUD=fps,devinfo,api`） | **800 / 800 フレーム（9.07 秒、88.2 FPS）**、`D3D_FEATURE_LEVEL_11_1`、`Turnip Adreno 7c+ Gen 3` |
| KMD / Adreno 642L 累計（`GpuWddmRender`） | **5,203 / 5,203 IB1 成功**（計 **997,162 PM4 DWORD**、平均 **260 µs**） |
| 保護違反 / CP HW フォールト / 表示専用復帰 | **`0x00000000` / `0x00000000` / `POST_STOP_PNP=OK`** |

## v158 `WddmMode=2` 実画面デスクトップ出力修正（2026-12-25）

### 原因と修正

- フル WDDM ディスプレイアダプタ上では `dwm.exe` が自動で WARP にフォールバックせず、`Versions=2` では毎フレーム `E_NOTIMPL` により `0x8898008D`（`MILERR_NO_HARDWARE_DEVICE`）で再起動ループ、`Versions=3` では空 `Draw` で真っ黒なプライマリをフリップしていた。さらに旧 WIP の `Present.Blt` も `EPI_DEVICE_ALLOCATION` ハンドル型と `VirtualAddressing` 構造体ストライドに不整合があった。
- [epiumd_warp.inc](../../src/epinephrine/umd/epiumd_warp.inc) を新設して新デフォルト **`Versions=4`** を実装：`epiumd.dll` 内で `d3d10warp.dll` をレンダラーとしてホストし、共有サーフェス・スワップチェーン・プライマリを Epinephrine 側に確保して KMD がフリップ／ブリット／スキャンアウトできるようにした（DxgKrnl トレース時の profile marker によるヒストリバッファ拒否も回避）。
- [epi_pblt.hxx](../../src/epinephrine/epi_pblt.hxx) / [present_blt.inc](../../src/epinephrine/wddm/present_blt.inc) で `Present.Blt` / `ColorFill` をクリーンに再実装し、dxgkrnl の制約に合わせてプライマリのみ非キャッシュ（`EPI_ALLOC_CACHED` 除外）に統一。単体テスト [pblt_test.cxx](../../tools/smmu_test/pblt_test.cxx) を追加。

### 実測結果（v20.0.2.158、WDDM mode 2 / profile 2、Probe 0/0）

| 項目 | 実測値 |
|---|---:|
| 物理フレームバッファ読み戻し（`0xE1000000`） | **25,918〜25,920 / 25,920 サンプル非黒**（1 Hz 読み戻しで動画更新確認、プライマリ差分 0） |
| Flip / ScanCopy 実績 | **779 Flip / 780 ScanCopy**（約 55 秒、DWM 安定稼働・再起動 0） |
| D3D11 フリップモデル SwapChain 試験 | **1,459 フレーム（38 秒）・Present 失敗 0・Device Removed 0・WARP 確保失敗 0** |
| Vulkan 認識維持 | `vulkaninfo --summary` で `Turnip Adreno 7c+ Gen 3` 認識継続 |
| ビルド・ホスト検証・復帰 | `stack_check=PASS`（544 関数、最大 1,920 B）、IRQ 検査全 PASS、C++ 全 12 スイート＋Python 7 本 PASS、`POST_STOP_PNP=OK`（mode 0 復帰済み） |

## v159〜v170 常時 WDDM デスクトップ化・斜めズレ・DWM クラッシュ修正（2026-12-26）

### 実装概要

- **安全フォールバック付き永続 WDDM（`EpiWddmMode=3`）**：[epi_vsync.cxx](../../src/epinephrine/epi_vsync.cxx) / [scanout_worker.inc](../../src/epinephrine/wddm/scanout_worker.inc) により、起動前に `EpiWddmBootStrikes` をインクリメントしてディスクへフラッシュし、15 秒の正常スキャンアウト稼働後に `0` へ自動クリア（`WddmBootHealthy=1`）。2 回連続で正常到達前に落ちた場合は自動で安全な表示専用モード（`0`）へフォールバック。
- **コールドブート自動 GPU 常駐（`EpiGpuAuto=1`）＋長期セッション対応**：[epi_gpu.cxx](../../src/epinephrine/epi_gpu.cxx) に揮発性レジストリラッチ（`REG_OPTION_VOLATILE` `Services\Epinephrine\BootState\GpuStarted`）を追加し、コールドブート初回のみ W-5a GPU（`0xBFFFFE80` / `0x87FFFF`）を自動起動（同一ブート内の再読み込みではウォーム RSCC を避けてデスクトップを維持）。[session.inc](../../src/epinephrine/runtime/session.inc) で永続モード時の 11 分上限を解除し、アイドル heartbeat を 1 Hz・最大 193 日（24 bit シーケンス上限 `0xFF0000`）へ変更。
- **永続 60 Hz W-4b ゼロコピー Flip（`EpiW4bFlip=2`）**：[bdd.cxx](../../src/epinephrine/bdd.cxx) / [epi_w4b.inc](../../src/epinephrine/epi_w4b.inc) / [display.inc](../../src/epinephrine/wddm/display.inc) により、`MmWriteCombined` VidMem に対する 10 MB キャッシュフラッシュを `__dsb` に置き換えて高速化し、`SetPowerState != D0`（シャットダウン・再起動・スリープ）時に MDP `VIG0` を `0xE1000000` へ確実に復帰。
- **DWM クラッシュ修正 ＆ 斜めズレ・アイコン崩れ根治**：
  - [epiumd_warp.inc](../../src/epinephrine/umd/epiumd_warp.inc) の `EpiWarpDeallocate` / `EpiWarpUnlockCb` / `EpiWarpDestroyDevice` で Epinephrine 側の解放・アンマップ前に `EpiWarpWait` で WARP 非同期ワーカースレッドを確実に待機し、フェンス追跡を 16 スロット＋待機済みスロット再利用へ拡張（`dwm.exe` の `0xC0000005` / `0xC00000AA` Use-After-Free クラッシュを解消）。
  - `d3d10warp.dll` が `OpenResource` で渡された pitch を無視し常に幅・高さを 2 ピクセル単位切り上げ（`pitch = ((w+1)&~1)*4`, `rows = (h+1)&~1`）で計算することを実測特定。[epi_surface.hxx](../../src/epinephrine/epi_surface.hxx) を新設して KMD（[objects.inc](../../src/epinephrine/wddm/objects.inc)）と UMD のレイアウト規則を完全統一し、[pblt_test.cxx](../../tools/smmu_test/pblt_test.cxx) にアサーションを追加。

### 実測結果（v20.0.2.168 / 最終署名版 v20.0.2.170）

| 項目 | 実測値 |
|---|---:|
| 斜めズレ・アイコン崩れ検証（幅・奇数高さ 62 ウィンドウ総当たり） | **62 / 62 ウィンドウ全ピクセル一致（0 ズレ）**（タスクマネージャ全タブ・タイトルバーアイコン・設定・エクスプローラー目視確認済み） |
| `dwm.exe` 安定性（タスクマネージャ／設定／エクスプローラー往復負荷） | **クラッシュ 0 回**（同一 PID 継続） |
| `WddmFlipMdp`（60 Hz ゼロコピー MDP Flip） | **GMU オン 1,288 / 1,288・GMU オフ 602 / 602、タイムアウト 0** |
| PnP 停止→再開（アプリ起動中） | **43 / 43 回成功（0.4〜2.6 秒）**（既知課題：GMU オン時の一度だけの再現未解明、メモ帳開閉時の `cdd.dll` 14.7 MB リーク、同一ブート ~70 回連続リロード時の連続 32 MB 枯渇） |
| ビルド・ホスト検証 | `stack_check=PASS`（547 関数、最大 1,952 B）、IRQ 検査 5/5 PASS、C++ 全 12 スイート＋Python 7 本 PASS |
