# ecdict-cli

基于 [ECDICT](https://github.com/skywind3000/ECDICT)（340 万词条）与 [Kaikki.org](https://kaikki.org/)（English Wiktionary 长释义 + 例句 + 词源）的轻量、极速 C++20 离线终端词典。

## 编译与安装

需要 `g++` (支持 C++20) 与 `libsqlite3`。

```bash
make && make install
```

安装后会生成 `~/.local/bin/ecdict` 以及快捷软链 `~/.local/bin/dic`。

## 离线词库位置

- **ECDICT 词库**（必需）：`~/.local/share/ecdict/stardict.db`（可用 `ECDICT_DB` 或 `--db` 覆盖）
- **Kaikki 详版英英词库**（可选，用于 `-e` / `-a`）：`~/.local/share/ecdict/kaikki-en.db`（可用 `KAIKKI_DB` 或 `--kaikki-db` 覆盖）

### 重建 Kaikki 词库

```bash
python3 scripts/build_kaikki_db.py /path/to/kaikki.org-dictionary-English.jsonl.gz \
  -o ~/.local/share/ecdict/kaikki-en.db
```

## 用法

```bash
dic serendipity           # 默认详版（ECDICT 中文 + Kaikki 长英文释义、例句、同反义词与词源）
dic -b serendipity        # 简洁模式（仅 ECDICT 音标、标签、词频、中文释义与词形）
dic -a serendipity        # 展开全部英文释义与例句
dic --no-etym apple       # 详版模式但不显示词源
dic went                  # 变形词自动展开原型释义
dic take off              # 查短语（若非短语则逐词查询）
dic -s serend             # 前缀搜索
dic serendpity            # 拼写错误自动给出候选建议
dic                       # 进入交互式查词模式（/s 搜索，/b 切换简洁模式，/a 全部展开）
echo apple | dic -b       # 管道输入
```
