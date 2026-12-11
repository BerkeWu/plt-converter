# PDF 行列对照表（打乱页序时写入）

导出 PLT→PDF 且开启「打乱页序」时，PDF 页面按随机顺序排列（拼接示意图固定第 1 页）。每页的页码仍是它在拼接网格里的真实 `行-列`，
同时把「PDF 第 i 页 = 第几行第几列」写成一张加密的小表藏进 PDF，供本软件日后的 PDF→PLT 读回并还原顺序。

## 存放位置
Info 字典的自定义键 `/HYLayout`（字符串，ASCII）。不放 XMP（压缩时会清掉 XMP，Info 会保留）。同一遍 QPDF 重写里设置 `/ViewerPreferences /PrintScaling /None`。
未打乱的文件没有这个键。

## 格式
`base64( nonce[8] || (payload XOR keystream(nonce)) )`

- `nonce`：8 字节，每次导出随机，小端。
- `keystream`：xorshift64（`s = nonce ^ 0x9E3779B97F4A7C15`，每字节：`s^=s<<13; s^=s>>7; s^=s<<17`，取 `(s>>24)&0xFF`）。
- `payload`：`"HYL1"` + `u16 页数` + 每页 `u16 行, u16 列`（小端，PDF 页序；示意图页 = `0xFFFF,0xFFFF`）+ `u32 CRC32(前面所有字节)`。

读取：`layouttable::read/decode`（`core/pdfz/layouttable.*`）。校验不过（魔数、长度、CRC）一律当作没有表。

## 体积
43 页样例：新增线条页码约 13~24 KB（含示意图格号），表约 0.3 KB，远小于 100 KB 上限。
