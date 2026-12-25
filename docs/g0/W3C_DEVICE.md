# v134 実機試験（2026-12-21）

Nothing Phone (1)、Mu-spacewar-v34-akat、Epinephrine 20.0.2.134。
EWDK 10.0.28000.0、ARM64 Release、スタック検査 495 関数、最大 1888 バイト。
v133 をエクスポート後、v134 の導入と表示専用モードでの起動を確認した。

## W-3c-0（FILL）

WDDM mode 2（1 回限り）、profile 2、Probe 0xBFFFFE80、Probe2 0x3FFFF。
稼働中に取得した WddmTrace v19 と GpuWddmBlit v1 の値を示す。

- GPU が FILL 21 件、70,896 KiB を処理。21 件とも CPU によるサンプル検査に合格。COPY 6 件、20,256 KiB は設定どおり CPU が処理した。
- 1,113 blit、GPU 最大 22,708 µs。再実行、検査不一致、ページングエラー、リセットはすべて 0 件。
- フェンス 50/50、割り込みによる完了 50 件、同時処理最大 8 件。重複とフォールバックは 0 件。
- 設定の自動解除を確認して表示専用モードへ復帰。GpuGmuStatus=0、GpuGmuKeepCx=0、GpuSessionState=2、デバイス正常。

初回と 2 回目はドライバの起動完了前に操作側から設定を解除し、コード 43 を観測した。表示専用モードへの復帰を毎回確認した。
再試行時はデバイス再起動コマンドの終了を初期化完了の判定に使わず、ドライバが設定を消費するのを待った。
初期化中は前回の診断値が残るため、進行中のステップと新しいトレースを確認する。

## W-3c-1（FILL と COPY）

端末を再起動して同じ UEFI を一時起動し、Probe2 を 0x7FFFF に変更した。その他の設定は上の試験と同じ。

- FILL 14 件（70,896 KiB）、COPY 4 件（20,256 KiB）。全 18 件、91,152 KiB を GPU が処理した。CPU 実行 0 件、再実行 0 件、検査不一致 0 件。検査対象は各断片の先頭と末尾の DWORD に限る。
- 1,431 blit。GPU 実行時間は合計 283,049 µs、最大 42,678 µs。ワーカー側の最大 124,179 µs は通知待ちなどを含む。GPU の 100 ms 制限とは測定区間が異なる。
- フェンス 54/54、割り込みによる完了 54 件、同時処理最大 8 件。ページングエラー、リセット、フォールバックは 0 件。
- 停止後の WddmMode、EpiGpuProbe、EpiGpuProbe2、GpuGmuStatus、GpuGmuKeepCx、InFlight、Watchdogs はすべて 0。デバイスの問題コード 0。今回の起動後の System ログで Display / DxgKrnl のイベントは 0 件。

## 診断ファイルの読み方

解析には `python tools/read_w3c.py GpuWddmBlit.bin` と
`python tools/read_w3c.py --worker WddmTrace.bin` を使う。
後者の fills と transfers は CPU と GPU の合計。verified は GPU で完了してサンプル検査を通った件数。
