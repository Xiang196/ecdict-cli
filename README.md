# ecdict-cli

基于 [ECDICT](https://github.com/skywind3000/ECDICT)（340 万词条）与 [Kaikki.org](https://kaikki.org/)（English Wiktionary 长释义 + 例句 + 词源）的轻量、极速 C++20 离线终端词典。

## 编译与安装

### 1. 安装依赖（Linux）

需要支持 C++20 的 `g++`、`libsqlite3` 与 `libreadline`（构建可选的 Kaikki 详版词库还需要 `python3`）：

```bash
# Debian / Ubuntu
sudo apt install g++ make libsqlite3-dev libreadline-dev curl python3

# Arch Linux
sudo pacman -S gcc make sqlite readline curl python

# Fedora
sudo dnf install gcc-c++ make sqlite-devel readline-devel curl python3
```

### 2. 编译并一键安装程序与词库

```bash
make install-all
```

等价于依次执行：

```bash
make install       # 编译并安装 ~/.local/bin/ecdict 与快捷软链 ~/.local/bin/dic
make install-db    # 自动下载并安装 ECDICT + Kaikki 离线词库
```

如果只需要最轻量的中文词库（无需下载和构建 Kaikki），可以只装 ECDICT：

```bash
make install && make install-ecdict
```

> 若系统默认未将 `~/.local/bin` 加入 `PATH`，可在 `~/.bashrc` 或 `~/.zshrc` 中添加：
> `export PATH="$HOME/.local/bin:$PATH"`

## 离线词库位置与管理

- **ECDICT 词库**（必需）：`~/.local/share/ecdict/stardict.db`（可用 `ECDICT_DB` 或 `--db` 覆盖）
- **Kaikki 详版英英词库**（可选，用于 `-e` / `-a`）：`~/.local/share/ecdict/kaikki-en.db`（可用 `KAIKKI_DB` 或 `--kaikki-db` 覆盖）

`scripts/install_db.sh` 支持断点续传、GitHub 下载失败自动切换 SourceForge 镜像、无 `unzip` 时自动回退 `python3` 解压，以及 SQLite 完整性校验：

```bash
./scripts/install_db.sh                       # 安装 ECDICT + Kaikki（已存在则自动跳过）
./scripts/install_db.sh --ecdict-only         # 仅安装 ECDICT
./scripts/install_db.sh --kaikki-only         # 仅安装/补装 Kaikki
./scripts/install_db.sh --force               # 强制重新下载并覆盖已有词库
GH_PROXY=https://ghfast.top/ make install-db  # 国内网络可配置 GitHub 加速前缀
./scripts/install_db.sh --kaikki-db-url <URL> # 直接下载预构建的 kaikki-en.db(.gz/.zst/.zip)
```

### 手动从本地 JSONL 重建 Kaikki 词库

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
