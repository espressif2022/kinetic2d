# Changelog

## 0.1.0 — 2026-11-26

- 从 emote_gfx 抽取 motion、mesh、覆盖率、clip 及最小显示对象依赖。
- 隔离 em_/EM_ 符号和 emote_motion/ 头文件，去除 LCD/touch/task 初始化依赖。
- 增加同步画布和图片解码器引用计数。
- 收入 Puppet nonzero 路径后端，增加预算超限统计。
- 独立 CMake / ESP-IDF 构建和 5 组主机检查。
