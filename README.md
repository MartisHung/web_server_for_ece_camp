# 檔案傳輸 server

Zig 0.16 寫的 HTTP 檔案伺服器。原始資料放 `shared_files/`,以壓縮包形式傳輸,
**在瀏覽器端解壓**、重新打包成一顆 `.zip` 給 client 下載。
- 給社會學分審查用 這份專案是因為 T2-503 不支援file-broadcasting 所以利用嘞zig語言撰寫嘞簡單得web-server讓學生可以簡單得利用"http://ServerIP抓取:server_port"抓取
## 執行

```bash
zig run main.zig
```

啟動時會問兩題:

```
今天是 Day 幾? (例如 1): 1      # 決定列表只顯示 Day1.* 的檔案
Answer 開放下載嗎? (y/N): n      # n = 鎖住 answer(見下)
```

然後瀏覽器開 `http://<你的IP>:8080/files`。

## 路由

| 路由 | 說明 |
|---|---|
| `GET /` | 302 導向 `/files` |
| `GET /health` | 回 `ok` |
| `GET /files` | 列出**當天** `DayN.*` 的壓縮包,每個附「解壓成 zip 下載」按鈕 |
| `GET /files/<name>` | 直接吐該檔的壓縮原始 bytes(強制下載) |
| `GET /gzip/<name>` | 同上(語意別名) |
| `GET /zstd/<name>` | 同上(語意別名) |
| `GET /static/fzstd.js` | 前端 zstd 解壓器(打包進 binary) |
| `GET /static/unpack.js` | 前端解壓 + 重組 zip 的邏輯 |

- 同時最多 **12** 個連線,多的排 kernel backlog。
- **Scanner trap**:路徑含 `.env` / `.ssh` / `passwd` 等會 302 導去一個 YouTube 影片。

## Answer 門禁

- 啟動選 **`n`(鎖住)**:`DayN.answer.*` 在列表隱藏,直接打會 302 導去 trap。
- 啟動選 **`y`(開放)**:answer 跟 source 一樣可列、可下載。
- answer 是**選配**的 —— 某天沒有 answer 檔(例如 Day3)就不用放,不影響運作。

## 檔案怎麼壓縮

檔名格式:**`Day{N}.{source|answer}.{tar.gz|tar.zst}`**,放進 `shared_files/`。
把要傳的資料夾(可含很多子目錄/檔案)打包成一顆 tarball:

```bash
# gzip 版(瀏覽器原生解,零依賴)
tar cf - Day1.source | gzip     > shared_files/Day1.source.tar.gz

# zstd 版(壓得比較好,前端用 fzstd 解)
tar cf - Day1.source | zstd -q  > shared_files/Day1.source.tar.zst
```

兩種放一種或都放都行;`/files` 會照副檔名判斷用哪種方式解。

## 前端解壓流程(點按鈕時,全在瀏覽器跑)

`fetch` 壓縮包 → `.gz` 用原生 `DecompressionStream` / `.zst` 用 fzstd 解 →
拆 tar → 用原生 `deflate-raw` 重新組成一顆 `.zip` → 下載 `DayN.source.zip`。

> 注意:`.zip` 這種已壓縮的內容再包 gz/zst 幾乎縮不了;這條管線的用途是
> 「前端解壓 + 統一交付成 zip」,不是為了縮小傳輸量。
