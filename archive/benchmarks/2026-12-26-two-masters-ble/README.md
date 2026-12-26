# Two masters beside Bluetooth, 2026-12-26

Raw data of [the result](../../../docs/evidence/bench/2026-12-26-two-masters-ble.md): the smoke test and the
two counted runs, nRF54L15 DK, before the fix, and the same with it. The `.txt` files are the tool's output. The JSON files
and logs are kept out of git (`.gitignore`). SHA-256:

```text
f95df3ed8bc748cd262c6ad299e5087697bcaa314de0ff966023daf7ac858fbd  smoke_l15.json
d9595ceb091368bca44f12fb7b23ebf33c6e4086d5493e01b63316b17f48aeba  two_master_l15_20261226-1.json
062b10f56e20f957cca09548cb8ddc823bef95f54ae8ca5a33b8bc114c887a9e  two_master_l15_20261226-2.json
8bd8806b6bf504eee0b29e2ee6db11681a9bf2eea2b42768ecfc7d538814cd5b  smoke_l15.json.console.log
b4bb3f12587d9a965270d29106f6a80ba7c10dcb70e820da6c12826055a3b345  smoke_l15.json.flash.log
059d5cde5196507539754787c8d616966acfb00b87da2e763b33c8f7c3f93133  two_master_l15_20261226-1.json.console.log
46f4f2d03e12c3a074665e97b4437cafbf302c44de8fda62e860ced07db366c6  two_master_l15_20261226-1.json.flash.log
deb37614b5e674f0c583bef6f8d7fce593d21e99b9756690640f3b744c8a34d6  two_master_l15_20261226-2.json.console.log
9f9a7608a02e0ae015f2edc11dbf4ca552d0d8c60c34aa372a20d1db6e40de73  two_master_l15_20261226-2.json.flash.log
```

With the fix, `smoke_fix*`, `fix_l15_*` and the joint report `fix_l15_report.txt`:

```text
34e1aa31fcfada3e0657a989a3bf5ce6469c9908052da288b3f759ed2d743d96  fix_l15_20261226-1.json
aba4de8a1531671c8b048f0c7350fdc63d1b986b6fc30abed2039a8c02ee8f38  fix_l15_20261226-1.json.console.log
c3c32ff7572892d60fdd128605477cd6a2d6c93fbbebda4f31e0ddefc1fe5cd2  fix_l15_20261226-1.json.flash.log
6cf4a02f66fd37f118651ab17e5b200f80d2bafefd07a00d8fa6976dad133691  fix_l15_20261226-2.json
f145cff10e04810d8054236ea841c632796d0388849db8a7e0b7cdba78d7a174  fix_l15_20261226-2.json.console.log
5e2da1e99480ce592973d5c863946bebdcaf322f2b4ab9baa9d05549114fdc39  fix_l15_20261226-2.json.flash.log
37ef317788df9e3120682dbaea2cb11abe6deb6b821d437716b95c92cd90b835  smoke_fix.json
c9cb681d0757ca74f0cd4992838470ffeba83042a1917eae529bfc07af386d29  smoke_fix.json.console.log
0a350e6a70a3fed3a7ae8c40985ca0ccfde3921eb2873bfc7ff1c94714eb8887  smoke_fix.json.flash.log
```
