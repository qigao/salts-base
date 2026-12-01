# Unicode 17.0.0 原始数据

原始 UCD、Emoji 和 IDNA 文件来自 [Unicode 官方版本目录](https://www.unicode.org/Public/17.0.0/)。
[Slate 工具清单](tools.json) 固定下载 URL。[归档校验锁](UCD-17.0.0.sha256) 和
[数据校验锁](fixtures-17.0.0.sha256) 固定 SHA-256。升级时同步更新 URL、摘要、生成表和一致性测试。

普通库构建编译已提交的 `unicode/src/*_data.h`。一致性测试从 `SALTS_UNICODE_DATA_DIR`
读取数据。表生成器默认读取仓库根目录下的 `build/unicode-data/17.0.0/`，多个编译器可共用这份缓存。
`BidiParagraphTest.txt` 是项目维护的 28 条派生用例，保留于 `unicode/test/data/`。

## 同步 Unicode 数据

在 `.env` 或进程环境设置 `SALTS_UNICODE_DATA_DIR`，然后从仓库根目录运行。

```sh
slate exec unicode-sync
```

该命令接管原 `unicode_data` 构建目标和数据下载脚本的工作。Slate 通过 `curl` 获取
`UCD.zip` 和两个独立的 IDNA 文件，先校验归档再解包。暂存目录为
`<SALTS_UNICODE_DATA_DIR>.slate-sync`，其中 `ucd/` 包含 ZIP 的全部 71 个文件。
Slate 校验暂存的 21 个输入文件后，将它们同步到缓存目录。同一缓存目录的同步需要串行执行。

使用下列命令离线校验已有缓存。缺失文件或 SHA-256 不匹配会使校验失败。

```sh
slate exec unicode-verify
```

CI 使用同一同步命令准备共享数据，缓存命中时直接校验。测试构建在使用各个 fixture
前由 Slate 校验对应文件。下载失败会终止同步，受限网络可配置环境的 HTTPS 代理及可信 CA。

## 重新生成

恢复后，从仓库根目录运行（Python 3.10+）：

```powershell
python unicode/tools/generate_names.py --check
python unicode/tools/generate_casefold_data.py --check
python unicode/tools/generate_normalization_data.py --check
python unicode/tools/generate_idna_data.py --check
```

以上生成器省略 `--check` 时更新已提交的表；使用自定义缓存时传入 `--data-dir <目录>`。
`test_idna` 的 Slate 构建任务会用锁定的 `IdnaMappingTable.txt`、`DerivedJoiningType.txt`
和 `Scripts.txt` 核对已提交的 `idna_data.h`。
`generate_case_data.py` 同样接受 `--data-dir`。其余生成器继续通过既有的
`--word-break`、`--grapheme-break`、`--derived-core`、`--derived-bidi-class`、
`--line-break`、`--unicode-data`、`--east-asian-width` 和 `--emoji-data` 参数指定缓存内
输入文件，并用 `--output` 指定生成头。生成器不查询宿主 Python 的 Unicode 数据库。
名称和别名生成到路径压缩 Trie。节点的连续子区间按边首字节排序，边尾部保存在共享字节池，
每 128 个节点使用一个绝对偏移和逐节点的 16 位偏移差。查询沿输入字节匹配边，在终止节点
读取码点。派生名称仍用 Unicode 规定的前缀和码点范围计算。

`test_unicode` 的 Slate 构建任务会用锁定的 `DerivedName.txt` 和 `NameAliases.txt`
复核生成表。名称全量检查工具 `unicode/test/verify_names.py` 接受 `--data-dir`，
使用与库 ABI 匹配的 Python 加载构建产物。

普通名称和别名按 ASCII 大小写不敏感匹配，空白和连字符必须一致。Hangul 和 CJK unified
名称要求大写。查询返回单个 scalar。

Unicode License V3 完整保留在 [LICENSE.txt](LICENSE.txt)，随库安装到
`share/licenses/SaltsCore/unicode/`。生成表和下载数据均遵循该许可。
