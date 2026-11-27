# siitool (vendored source) — ESI XML → SII EEPROM 转换

来自 upstream [synapticon/siitool](https://github.com/synapticon/siitool) (v2.3, master)。
仅保留库源码（移除 CLI main.c），供 ecatd 编译进进程内。

已应用 4 处上游修复（相对 synapticon master）：
1. esi.c: XML 解析失败路径双重释放 sii → free(): invalid size（删重复 sii_release）
2. main.c 无关（这里未收录 main.c）；相关的是 esi_init_string 返回值处理
3. read_input size 传实际字节数（未收录 main.c）
4. main.c BOM 偏移（未收录 main.c）

（main.c 修复不影响本库；本库仅暴露 esi_init_string/esi_parse/esi_get_sii/sii_generate/sii_write_bin）
