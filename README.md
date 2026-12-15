# HQMarket

HQMarket 是独立的 C++20 行情数据服务。服务通过 CPython 3.12 嵌入
MooTDX、AKShare、腾讯和新浪，并以 TCP/Protobuf 提供实时订阅，以 HTTP 提供健康检查、
指标和历史查询。

## 端口与接口

- TCP `9901`：`4-byte big-endian length + CRequest(RequestData)`。
- HTTP `9902`：`/health`、`/metrics`、`/v1/instruments`、`/v1/quotes?instrument=600519.SSE`、`/v1/bars?instrument=600519.SSE`。
- 通信协议：`request/request.proto`；具体行情消息定义位于 `request/v1/market.proto`。

TCP 客户端认证后可通过 `CRequest.cmd` 发送 `auth`、`subscribe`、`unsubscribe`、`heartbeat`、`query_quote`、`query_bars`。
响应及推送的具体 protobuf 由 `CData` 保存，序列化后映射到 `CRequest.ret["data_type"]`
和 `CRequest.ret["data"]`；关联与推送元数据位于 `ret` 中的 `request_id`、`sequence`、
`server_time_ms`。订阅或退订
`CHANNEL_QUOTE`、`CHANNEL_DEPTH`。服务返回逐项 `SUBSCRIPTION_ACK`，订阅最新价时若缓存已有
快照，会在 ACK 后立即发送一条 `QUOTE`，之后持续推送实时数据。

报价查询使用 `cmd=query_quote`，K 线查询使用 `cmd=query_bars`，参数通过 `CRequest.extra`
传递。服务以相同的请求 ID 返回 `QueryResponse`。TCP 历史查询支持 `intraday`、`bar_1m` 和 `bar_1d`。

## 行情源与调度

`CHQEngine` 负责缓存、落库和日线确认。`CHQProviderManager` 负责订阅、扫描、批量补缺、历史查询、熔断和恢复探测。每个 `IHQProvider` 声明支持的市场和通道。Python 适配器只访问自己的上游。

在 `ini/system.ini` 中按优先级填写逗号分隔的源名称，重启生效。交易所不受支持、初始化失败或配置禁用的源会跳过。可设置 `[HQProvider.akshare]` 下的 `enabled=0` 单独禁用该源。证券别名和行业目录目前依赖 AKShare。

| 配置段 | 实时快照及盘口 quote | 分时 intraday | 分钟 bar_1m | 不复权日线 bar_1d |
| --- | --- | --- | --- | --- |
| HQRoute.AShare | mootdx,tencent | 分钟线优先，mootdx 备用 | akshare,sina,tencent | akshare,tencent,sina |
| HQRoute.BSE | tencent,mootdx | 分钟线收盘价 | sina,akshare,tencent | sina,akshare,tencent |
| HQRoute.HK | akshare,tencent | tencent,akshare | akshare | akshare,tencent |

- 实时请求把缺失的标的交给下一家。历史请求在异常或空结果时继续尝试下一家。无有效数据时保留上游错误，正常空结果和不支持的通道不计入熔断。若快照有成交量且查询覆盖对应日线或从开盘到快照时刻的分钟线，空结果按异常处理。
- 新浪用 sh、sz、bj 前缀查询沪深京股票，分钟和日线分别使用 scale=1 和 240，单次最多请求最近 1970 条。北交所分时使用实际分钟线，稀疏成交不补点。分钟线优先保留主源的交易日，更早的日期可向后续源查询。不同源可能单列集合竞价，同日不逐点拼接上游响应。返回范围不保证覆盖所有交易分钟。
- `[HQProvider]` 默认 `failures=2`、`cooldown_seconds=30`。连续错误按源、交易所、通道隔离，冷却后允许单次探测。每条路由最多 4 个在途请求。`/metrics` 的 `hqmarket_provider_requests_total`、`hqmarket_provider_errors_total` 和 `hqmarket_provider_circuit_open` 可核对切换过程。`/health` 返回 `realtime` 和 `history` 状态。
- HTTP 查询示例为 `/v1/bars?instrument=000006.SZSE&channel=intraday&begin_time_ms=1797292800000&end_time_ms=1797325200000`。A 股分时优先使用分钟线收盘价和成交量。无分钟线时按 `intraday=mootdx` 查询沪深最近 10 个自然日内的完整 240 点交易日，按上午和下午交易时段标注时间。分时点只返回时间、价格、精度、成交量和来源。
- 港股分时走 `[HQRoute.HK]` 的 `intraday=tencent,akshare`。腾讯多日接口按日转换累计成交量和成交额，进程内最多保留 128 只证券各 10 日数据，15 秒内复用。新启动时腾讯通常只有 5 日，更早的日期由 AKShare 分钟线补充，缺失时只返回可用数据。
- TCP 的 `MARKET_BARS_QUERY` 支持 `channel=intraday`，可选 `trading_days=1..10` 表示期望的交易日数，供港股路由决定是否继续补历史。返回范围以起止毫秒为准，客户端截取最后 N 个交易日。`QueryResponse.channel=7`，复用 `bars` 的时间、收盘价、价格精度、成交量、成交额和来源字段，开高低字段未设置。该通道仅用于分时展示。
- HTTP 支持 `bar_5m`、`bar_15m`、`bar_30m`、`bar_60m`、`bar_1w` 和 `bar_1mon`。按查询范围内可用的分钟或日线聚合，首尾周期可能不完整。聚合结果不标为已确认收线。
- 时间以 Unix 毫秒表示。A 股成交量以股计，价格精度为 4，成交额以分计。HTTP K 线的 `turnover` 缺失时为 `null`。新库使用 `hq_bar`、`hq_screen_window` 和 `hq_screen_import`，不读旧表或迁移旧数据。发布时需同步服务、Python 脚本、INI 和 tools 目录。

## 运行

HQMarket 要求随服务部署 `runtime/python`，并在 `ini/system.ini` 中配置访问令牌：

```ini
[HQMarket]
token=replace-with-a-random-token
home=/opt/hqmarket
```

`home` 可留空；程序会依次使用 `HQMARKET_HOME` 环境变量和当前工作目录作为回退。

使用 `deploy/stage-python.sh` 在Linux x64发布目录中创建固定Python 3.12运行时，
使用 `deploy/package-contract.ps1` 生成协议包。Wind不属于本仓库，本阶段不会修改。

## 构建与测试

正式程序通过 `HQMarket.sln` 中的 `HQMarket/HQMarket.vcxproj` 进行 VS Linux 远程构建。目标机需要 Python 3.12 开发文件和 SQLite3 开发库。

根目录 CMake 仅转接 `HQMarket/system/tests` 的离线路由测试，不再保留已删除的 CoreTests/CFrameCodec 测试目标。测试依赖及可选命令见下文；不作为正式程序构建入口。

## 服务分层

`CBootLoader` 创建并持有网络端点、PythonRuntime、`CHQService` 和 `CHQCenter`，统一绑定 TCP/HTTP 入口和行情回调。`CHQCenter` 只借用行情服务指针，管理认证、心跳、请求转发和网络发送；查询、订阅关系、行情转换、缓存和数据源由 `CHQService` 及其持有的 `CHQEngine` 管理。行情源回调经中心转交服务，服务通过固定响应回调向指定 client 回包或推送，不直接调用网络发送接口。

查询仍采用同步返回，保留原请求 ID；行情推送的请求 ID 为 0。订阅共享、ACK 后补发缓存快照、HTTP 路径和响应格式保持原有行为。退出时先停止网络循环并排空 TCP 异步请求、清除入口回调，再停止行情源并关闭记录器，解绑和销毁中心、服务，最后释放网络、数据库和 PythonRuntime。

离线路由测试使用真实中心、服务、行情聚合层、缓存及 SQLite 记录器，替换 TCP/HTTP 传输、PythonRuntime 和行情源边界，不连接外部行情或 MySQL。可单独构建：

```sh
cmake -S HQMarket/system/tests -B build-routing -DHQMARKET_DEPS=/path/to/dependency-bundle
cmake --build build-routing
ctest --test-dir build-routing --output-on-failure
```

依赖目录结构为 `include/debug` 和 `libs/debug`，可通过 `HQMARKET_MODE` 选择其他配置；Windows 运行时还需将对应依赖 DLL 所在目录加入 PATH。

## 全市场扫描试运行

在 `ini/system.ini` 的 `[System]` 下设置 `allmarket_scan=1` 后启动 HQMarket。配置缺省或值不为 1 时关闭扫描。使用 `hq_sqlite=hqmarket.db` 指定 SQLite 文件。相对路径以执行目录下的 `data/` 为基准，也可配置绝对路径。缺省时使用 `data/hqmarket.db`。服务会批量扫描 MySQL 已发布的证券目录，在 SQLite 保存最近一次发布的轮次。快照返回实际采集起止时间、有效报价数和目录标的数，供调用方判断覆盖情况。

后台每五分钟读取 MySQL 业务表并比较实际内容，按北京时间切换交易日状态。刷新失败时保留原目录并重试，新目录在扫描轮次边界生效。下列 CSV 清单可用作独立导入时的整理来源。

深圳 ETF 和 LOF 可使用交易所清单导出的 `ini/szse_etf.csv` 和 `ini/szse_lof.csv`。每个文件用 UTF-8 编码，不含表头，每行依次填写六位证券代码和证券简称。有效文件优先用于对应的深圳基金类别；缺失或校验失败时尝试东方财富目录。部署方负责更新这两个文件。

公募 REITs 归入基金扫描范围。上交所使用交易所公募 REITs 分类，深交所使用官方不动产基金清单导出的 `ini/szse_reits.csv`，文件格式与深圳 ETF、LOF 名录相同。

沪深北指数可分别通过 `ini/sse_indices.csv`、`ini/szse_indices.csv` 和 `ini/bse_indices.csv` 补充行情源缺少的目录项。文件按交易所目录导出，每行填写六位代码和指数名称。

港交所官方名录中的活跃证券可通过 `ini/hk_supplement.csv` 补充到港股扫描目录，每行填写五位代码及名称。港股盘中扫描可用备用源补齐缺失或无效报价，备用记录须为同日报价且有成交。

如转债行情源仍列出已确认退出上市范围的证券，可在 `ini/inactive_convertible_bonds.txt` 中按行填写 `代码.交易所`，并用 `#` 添加证据说明。名单在刷新证券目录时读取，适用于有交易所或发行人证据的退出记录。

- 沪深全市场概况使用 HTTP `GET /v1/market/overview` 或 TCP `MARKET_QUOTE_QUERY` 的 `extra.view=market_overview`。TCP 在 `extra.market_overview` 返回与 HTTP 相同的 JSON。状态为 `complete`、`partial` 或 `preparing`。成交额字段 `turnover_cents` 以人民币分表示，`historical` 标识历史完整快照。
- 启用 `allmarket_scan=1` 后，从同轮沪深 A 股报价生成概况。经核验的当日境内参考清单可为个股填写 `limits=跌停价,涨停价`（价格乘以 10000 后的整数）或 `no_price_limit`。限价资料不足时，`limit_up` 和 `limit_down` 返回 JSON `null`。
- HTTP 使用 `GET /v1/market/snapshot`。TCP 使用 `MARKET_QUOTE_QUERY`，请求 `extra.view=market_snapshot`，响应从 `extra.market_snapshot` 读取同结构的 JSON。
- TCP 客户端也可在 `MARKET_QUOTE_QUERY` 的请求中填入 Protobuf `market_snapshot_query`，并从响应的 `market_snapshot_page` 读取分页和行情。两种 TCP 请求形式使用相同的筛选、分榜和轮次规则。
- `scope` 可选 `a_share`、`index`、`fund`、`convertible_bond` 或 `hk`。指定 `board=gainers`、`losers` 或 `turnover` 查询榜单，默认榜单范围为 A 股。用 `partial=1` 显式允许部分覆盖榜单。
- 下一页沿用首屏的 `version`、`scope`、`board` 和 `partial`，以 `next_offset` 作为 `offset`。`limit` 默认 100，最大 500。收到 `version_expired` 时重新读取首屏。
- 默认快照返回境内轮次，港股用 `scope=hk` 查询独立发布和恢复的轮次。`prior_date=true` 表示轮次来自较早的本地自然日，该轮次仍可查快照，榜单显示准备中。
- 将独立上市清单导出到执行目录的 `ini/market_reference_cn.txt` 和 `ini/market_reference_hk.txt`。首行写 `YYYYMMDD`，后续每行写一条扫描范围内的 `代码.交易所`，例如 `600519.SSE`。每轮对账，日期和证券集合一致才返回 `directory_verified=true`。清单缺失或不一致时，榜单需用 `partial=1` 显式查看试运行结果。
- 交易日由执行目录 `ini/system.ini` 的 `[System]` 统一配置。沪深使用 `holiday_list`，港股使用 `holiday_list_hk`。分号分隔单日和闭区间，例如 `20260101;20260217-20260219;`。剔除周末和对应市场的假期，半日市按普通交易日处理。每年结束前追加下一年度的完整假期，保留历史年度。缺少对应年份时停止该市场的日历判断，跨年查找也需要相邻年度配置。
- C++ 通过 `datetime::TradingCalendar` 判断交易日及前后交易日。扫描在启动和切日时读取配置，可选的 `ini/market_sessions.txt` 只限定交易日内时段。每行依次为日期 YYYYMMDD、市场 CN 或 HK、北京时间起止分钟（左闭右开），空白分隔，支持多段。
- 沪深不复权历史日线回源时，同源同价格精度的开高低收和成交量须与保存值一致，且同次返回下一交易日的有效成交。符合条件的无标记记录写入本地版本 1、依据 `cn-none-calendar-v1` 和北京时间 15:00 结束时间。港股不补标。
- 当天沪深日线从北京时间 15:05 起可用同证券、同源、同精度的非过期收盘快照复核。交易所时间须在 15:00 及以后，接收时间不得早于交易所时间或晚于当前时间。开高低收与成交量须同时匹配快照和原记录。仅用于历史预热，不发布实时收盘信号。
- `tools/review_daily.py` 由 `hqmarket-review-daily.timer` 每天北京时间 15:30 启动，休市跳过。通过本机 HTTP 接口对本年度最近 30 天内有日线的沪深标的最多复查两轮，只读 SQLite 检查落库。查看 `journalctl -u hqmarket-review-daily.service` 的 pending 列表。该任务不下载选股包，不填造缺失成交。

- 港股参考清单每条证券后填写 `stock` 或 `other`，例如 `00700.HKEX stock`。港股榜单只收录已核验的股票。同日参考清单与行情目录有差异时，`partial=1` 可查看其中已核验的股票，常规榜单仍要求完整对账。境内和港股记录都可在末尾追加 `halted` 表示已确认停牌，停牌不计入缺失数并从榜单排除。
- 参考清单可以附加 `pre_close=123400`，表示经过核验的当日参考昨收为 12.3400。若确认当天需要使用参考昨收、但尚无可靠值，填 `pre_close=unknown`。该标的仍可查询快照，但不参与涨跌幅排名。修正随快照入库，供同一轮分页和榜单使用。

## 正式程序构建入口

正式程序统一从 Visual Studio 解决方案构建，以 `.vcxproj` 为准。仓库中的 CMake 入口仅用于辅助验证，不作为正式程序构建、发布或验收依据。

打开 `HQMarket.sln`，选择 `HQMarket/HQMarket.vcxproj`，使用 VS Linux 远程构建，配置为 Debug 或 Release、平台 x64；需在 VS 中配置 Linux 连接及工程所需依赖。
本次仅核对解决方案及工程文件，不执行编译、链接或运行测试。

## 发布证券主数据

Debug 和 Release 的建库 SQL 会初始化 MySQL 证券表及固定代码字典。SQLite 继续保存 K 线缓存和行情快照。运行导入器需要 Python 和 `mysql-connector-python`。通过环境变量提供 `HQMARKET_MYSQL_HOST`、`HQMARKET_MYSQL_PORT`、`HQMARKET_MYSQL_USER`、`HQMARKET_MYSQL_DATABASE` 和 `HQMARKET_MYSQL_PASSWORD`。导入账户须能读写证券表和发布表。

`tools/security_examples` 提供各数据集与自动生成模板的格式示例。正式发布请替换为已核验的完整名录、每日状态和行业数据。在隔离数据库可使用示例完成导入演练。

```sh
python tools/import_security.py directory security.csv --date 20261201 --dry-run
python tools/import_security.py daily security_daily_status.csv --date 20261201 --dry-run
python tools/import_security.py industry industry_dic.csv --members security_industry.csv --scheme sw --date 20261201 --dry-run
```

行业字典 CSV 支持 `code,name,level,parent_code,index_code`。申万指数代码存储为不带
`.SI` 的代码，例如 `801010`。导入时会去掉申万代码的 `.SI` 后缀。旧版四列 CSV
仍可导入，已有指数代码会保留，新行的指数代码为 NULL。

单独导入任一行业表时，位置参数填写该表的 CSV。成分关系 CSV 仍需包含该分类方案在指定日期的完整有效关系。

```bash
python tools/import_security.py industry industry_dic.csv --table industry_dic --scheme sw --date 20261202 --dry-run
python tools/import_security.py industry security_industry.csv --table security_industry --scheme sw --date 20261202 --dry-run
```


先发布目录，再发布每日状态和行业。确认预检输出后去掉 `--dry-run` 以提交。日期使用北京时间的 `YYYYMMDD`。价格列填写十进制价格，最多四位小数，导入器转为定点整数。每日状态按证券和交易日增量导入，文件缺席的已有记录保留。同一行业体系按生效日发布完整成员集。行业定义需要保留历史代码。HQMarket 每五分钟读取业务表。直接修改已提交的业务数据后，下一次成功刷新即生效。内部 C++ 批量修改接口按字段校验预期旧值，只将实际变化写入 MySQL，提交后更新内存。证券档案、每日状态和行业归属可通过该接口修改，行业字典由导入器维护。


HQMarket 在 MySQL 表初始化后、行情缓存加载前执行启动补录。历史补录从库中最近一个早于当天的
有记录日期开始，包含该日，按日期依次读取已有 CSV 或恢复待发布内容。空库从最早已有的历史文件开始。
缺少文件或证券记录仍不完整的日期记入待补列表。北京时间 09:15 前，启动时尝试用盘前快照生成上一工作日的文件。
工作日 09:15 起，启动时尝试获取当日行情并生成当天缺失的记录，盘后仍可执行。
脚本逐条校验交易所日期和参考昨收，行情日期不符的证券继续待补。更早日期仍使用对应日期的 CSV 或待发布文件。
生成时从 MySQL 的 `security` 表筛出目标日有效的沪深股票，按证券代码和市场匹配
目标日前最近一日的 `security_daily_status`，沿用已有交易状态和限价信息。
没有历史记录的证券以 `unknown` 初始化。参考昨收来自目标日行情，涨跌停价按已确认的规则重算。
启动补录及定时任务均保留当日 CSV 已有的行。缺少匹配日期的报价时，该证券继续待补。
周末和节假日按沪深日历回退到最近交易日，并校验行情时间。

从 `exec/debug` 或 `exec/release` 启动时，需将 `publish_daily_status.py` 和
`import_security.py` 部署到项目的 `tools` 目录，并确保 `/usr/bin/python3` 可导入
`mysql.connector`，服务账户可访问 `/root/csv`。启动补录与定时任务共用发布锁。
工作日 15:05 前启动会尝试启动已安装的定时器，服务账户须有权限操作该单元。
补录失败或超时，HQMarket 继续加载库中已提交的数据。

### 自动发布每日状态

已有历史 CSV 可以按实际交易日命名后导入，供后续日期作为状态底稿。
有限价的证券使用最近一日已入库的参考昨收和上下限验证固定比例，只有按 0.01 元价格单位唯一复算成功才采用该比例。
无法确认限价规则时，生成行的限价状态填写 `unknown`。如果有新证券或当日规则变动，可传入 `--rules` 指定目标日有效证券的规则覆盖文件，
格式参见 `tools/security_examples/security_daily_status_template.csv`。
自动脚本直接使用腾讯行情适配器，只有交易所时间属于当天且参考昨收有效的报价才参与计算。
日期文件中的交易状态由人工维护，录入 `normal`、`halted` 或 `unknown`。

在对应行情服务器原项目目录安装 `tools/systemd` 下的两个单元，确认 `/usr/bin/python3` 可以导入
`mysql.connector`。如果依赖单独安装，通过 `/etc/sysconfig/hqmarket-daily-status` 设置 `PYTHONPATH`。
导入账户来自 `exec/release/ini/system.ini` 的 `[MySQL]`，单元需有模板、输出目录和配置文件访问权限。
用 `systemctl daemon-reload` 加载后启用 `hqmarket-daily-status.timer`，用
`journalctl -u hqmarket-daily-status.service` 查看生成与缺失数量。

每天的输出位于 `/root/csv/security_daily_status_YYYYMMDD.csv`。修改当天的日期文件后，用同一个发布入口重导，避免与自动任务并发：

```sh
python3 tools/publish_daily_status.py --exec-dir exec/release \
  --output /root/csv \
  --import-only 20261203
```

自动任务保存隐藏的同日发布状态文件，记录已处理规则、开盘扫描请求和待入库内容。任务异常退出后会继续发布完整的待处理文件。
编辑待发布文件后请用上述入口显式重导。HQMarket 重启后直接加载 MySQL 中已提交的当日数据。

每次正式导入每日状态都会在同一事务记录一次全市场扫描请求，包括内容相同的重导。
定时任务在北京时间 09:30 后另请求一次开盘扫描，不改写每日状态。
HQMarket 刷新目录缓存后，在下一轮全市场扫描使用新配置。扫描仍受交易时段和 `allmarket_scan` 配置控制。


## 智能选股数据

`MARKET_STOCK_SCREEN_QUERY` 使用当日沪深 A 股市场快照和 SQLite 中已有的不复权日线。突破比较最新成交价与前 N 个已完成交易日的最高价，N 支持 1 到 60。可用时，成交量比值为当日累计成交量除以前五个交易日的平均全天成交量，快照与日线均以股为单位。

接口返回快照时间、扫描范围数量、数据不足数量和命中总数，最多展示 200 只。日线缺失时计入数据不足，查询过程中不向提供商逐只回源。新数据库需要先积累或批量导入对应日线才能达到全市场覆盖。

#### 本地日线包导入

在行情服务器把已获授权的通达信沪深不复权日线 ZIP 放入 `/root/projects/HQMarket/exec/release/data/screen-inbox/`。按北京时间的**目标选股日**命名，例如 `20261215.zip` 应包含截至上一交易日的历史。先上传为 .part，完成后在同目录改名。旧包由提供方自行归档，任务不会删除文件。

将 tools/systemd 下的两个单元安装到 /etc/systemd/system，执行 `systemctl daemon-reload` 和 `systemctl enable --now hqmarket-screen-daily.timer`。任务每五分钟检查一次，网络隔离，无下载。缺包或无当日快照时等待。用 `journalctl -u hqmarket-screen-daily.service -n 20` 查看导入数量、跳过数量或报错。

包内需含 sh000001.day、sz399001.day 和按交易所前缀命名的个股 .day 文件。两指数的上一交易日须一致，收盘价须与当日快照昨收相符。仅取上一交易日有成交的股票，排除当日及未来记录，最多取 60 个交易记录。五日成交量合计保留股数。有效窗口在同一事务中写入 hq_screen_window，同日换包仅替换有效标的，未变更的包跳过。查询按快照交易日读取，优先使用匹配窗口，缺失时仍可使用原有已收线日线。此工具不写策略日线。
