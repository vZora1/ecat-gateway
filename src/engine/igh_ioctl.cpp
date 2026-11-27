/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 */
/**
 * @file    igh_ioctl.cpp
 * @brief   IgH ioctl 封装实现
 */
#include "igh_ioctl.hpp"

#include <cerrno>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>

namespace ecat {

namespace {
std::string dev_path(int master_index)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "/dev/EtherCAT%d", master_index);
    return buf;
}

std::string cstr(const int8_t *s, size_t max)
{
    return std::string((const char *)s, strnlen((const char *)s, max));
}
} // namespace

bool igh_rescan(int master_index, std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    int rc = ::ioctl(fd, ECAT_IOCTL_MASTER_RESCAN);
    int saved_errno = errno;  // Save errno before close
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_MASTER_RESCAN failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    return true;
}

bool igh_request_state(int master_index, uint16_t position, uint8_t al_state,
                       std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_state_t st {};
    st.slave_position = position;
    st.al_state       = al_state;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_STATE, &st);
    int saved_errno = errno;  // 在 close 前保存, 否则错误信息可能被 close 覆盖
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_STATE failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    return true;
}

/** 查询从站 AL 状态 (快速 ioctl)。从站不存在/无响应时返回 false。 */
bool igh_slave_al_state(int master_index, uint16_t position, uint8_t &al_state,
                        std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_state_t st {};
    st.slave_position = position;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_STATE, &st);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_STATE failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    al_state = st.al_state;
    return true;
}

bool igh_get_sync_info(int master_index, uint16_t slave_position, uint32_t sync_index,
                       uint8_t &pdo_count, std::string &errmsg,
                       uint16_t *phys_addr, uint16_t *default_size)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_sync_t s {};
    s.slave_position = slave_position;
    s.sync_index     = sync_index;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SYNC, &s);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SYNC failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    pdo_count = s.pdo_count;
    if (phys_addr)   *phys_addr   = s.physical_start_address;
    if (default_size) *default_size = s.default_size;
    return true;
}

bool igh_get_pdo_info(int master_index, uint16_t slave_position, uint32_t sync_index,
                      uint32_t pdo_pos, uint16_t &index, uint8_t &entry_count,
                      std::string &name, std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_sync_pdo_t pdo {};
    pdo.slave_position = slave_position;
    pdo.sync_index     = sync_index;
    pdo.pdo_pos        = pdo_pos;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SYNC_PDO, &pdo);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SYNC_PDO failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    index       = pdo.index;
    entry_count = pdo.entry_count;
    name        = cstr(pdo.name, ECAT_IOCTL_STRING_SIZE);
    return true;
}

bool igh_get_pdo_entry_info(int master_index, uint16_t slave_position, uint32_t sync_index,
                            uint32_t pdo_pos, uint32_t entry_pos,
                            uint16_t &index, uint8_t &subindex, std::string &name,
                            std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_sync_pdo_entry_t e {};
    e.slave_position = slave_position;
    e.sync_index     = sync_index;
    e.pdo_pos        = pdo_pos;
    e.entry_pos      = entry_pos;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SYNC_PDO_ENTRY, &e);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SYNC_PDO_ENTRY failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    index    = e.index;
    subindex = e.subindex;
    name     = cstr(e.name, ECAT_IOCTL_STRING_SIZE);
    return true;
}

bool igh_get_sdo_entry_desc(int master_index, uint16_t slave_position, uint16_t sdo_index,
                            uint8_t subindex, std::string &description,
                            std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_sdo_entry_t e {};
    e.slave_position      = slave_position;
    e.sdo_spec            = (int)sdo_index;   // positive: index
    e.sdo_entry_subindex  = subindex;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SDO_ENTRY, &e);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SDO_ENTRY failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    description = cstr(e.description, ECAT_IOCTL_STRING_SIZE);
    return true;
}

bool igh_get_sdo(int master_index, uint16_t slave_position, uint16_t sdo_position,
                 uint16_t &sdo_index, uint8_t &max_subindex, std::string &name,
                 std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_sdo_t sdo {};
    sdo.slave_position = slave_position;
    sdo.sdo_position   = sdo_position;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SDO, &sdo);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SDO failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    sdo_index    = sdo.sdo_index;
    max_subindex = sdo.max_subindex;
    name         = cstr(sdo.name, ECAT_IOCTL_STRING_SIZE);
    return true;
}

bool igh_sdo_upload(int master_index, uint16_t slave_position, uint16_t sdo_index,
                    uint8_t subindex, std::vector<uint8_t> &data,
                    std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }

    uint8_t buf[256] = {0};
    ecat_ioctl_slave_sdo_upload_t u {};
    u.slave_position    = slave_position;
    u.sdo_index         = sdo_index;
    u.sdo_entry_subindex = subindex;
    u.target_size       = sizeof(buf);
    u.target            = buf;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SDO_UPLOAD, &u);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SDO_UPLOAD failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    if (u.abort_code != 0) {
        char buf[32];
        std::snprintf(buf, sizeof(buf), "SDO abort 0x%08X", u.abort_code);
        errmsg = buf;
        return false;
    }
    /* 防御性截断: 内核最多写入 target_size 字节, 但返回的 data_size 可能
     * 大于缓冲区 (若固件返回数据超过请求大小且内核未严格校验), 直接按
     * data_size 取会越界读栈缓冲区。 */
    if (u.data_size > sizeof(buf))
        u.data_size = sizeof(buf);
    data.assign(buf, buf + u.data_size);
    return true;
}

bool igh_sdo_download(int master_index, uint16_t slave_position, uint16_t sdo_index,
                      uint8_t subindex, const std::vector<uint8_t> &data,
                      std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }

    // 内核 copy_from_user 读取该缓冲, 用局部可写拷贝
    std::vector<uint8_t> buf = data;
    ecat_ioctl_slave_sdo_download_t d {};
    d.slave_position     = slave_position;
    d.sdo_index          = sdo_index;
    d.sdo_entry_subindex = subindex;
    d.complete_access    = 0;
    d.data_size          = buf.size();
    d.data               = buf.empty() ? nullptr : buf.data();
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SDO_DOWNLOAD, &d);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SDO_DOWNLOAD failed: " +
                 std::string(std::strerror(saved_errno));
        return false;
    }
    if (d.abort_code != 0) {
        char ab[32];
        std::snprintf(ab, sizeof(ab), "SDO abort 0x%08X", d.abort_code);
        errmsg = ab;
        return false;
    }
    return true;
}

bool igh_sdo_download_complete(int master_index, uint16_t slave_position,
                               uint16_t sdo_index, const std::vector<uint8_t> &data,
                               std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }

    // 内核 copy_from_user 读取该缓冲, 用局部可写拷贝
    std::vector<uint8_t> buf = data;
    ecat_ioctl_slave_sdo_download_t d {};
    d.slave_position     = slave_position;
    d.sdo_index          = sdo_index;
    d.sdo_entry_subindex = 0;
    d.complete_access    = 1;      // 整对象访问 (数据自 sub0 起连续)
    d.data_size          = buf.size();
    d.data               = buf.empty() ? nullptr : buf.data();
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SDO_DOWNLOAD, &d);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SDO_DOWNLOAD (complete) failed: " +
                 std::string(std::strerror(saved_errno));
        return false;
    }
    if (d.abort_code != 0) {
        char ab[48];
        std::snprintf(ab, sizeof(ab), "SDO abort 0x%08X (complete access)", d.abort_code);
        errmsg = ab;
        return false;
    }
    return true;
}

bool igh_sii_read(int master_index, uint16_t slave_position,
                  std::vector<uint16_t> &words, uint32_t max_words,
                  std::string &errmsg)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    /* 只能读从站实际 SII 大小 (sii_nwords, 内核按它检查 offset+nwords)。
     * 请求超过 sii_nwords 会返回 -EINVAL; 所以 nwords 取 min(4096, max_words),
     * 校验场景传写入的字数即可覆盖。 */
    uint32_t nwords = max_words ? max_words : 1;
    if (nwords > 4096) nwords = 4096;
    std::vector<uint16_t> buf(nwords);
    ecat_ioctl_slave_sii_t s {};
    s.slave_position = slave_position;
    s.offset         = 0;
    s.nwords         = nwords;
    s.words          = buf.data();
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SII_READ, &s);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SII_READ failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    buf.resize(s.nwords);
    words = std::move(buf);
    return true;
}

bool igh_slave_reg_read(int master_index, uint16_t slave_position,
                        uint16_t address, uint8_t *data, size_t size,
                        std::string &errmsg)
{
    if (!data || size == 0) {
        errmsg = "invalid buffer";
        return false;
    }
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }
    ecat_ioctl_slave_reg_t r {};
    r.slave_position = slave_position;
    r.emergency      = 0;
    r.address        = address;
    r.size           = size;
    r.data           = data;
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_REG_READ, &r);
    int saved_errno = errno;  // 在 close 前保存
    ::close(fd);
    if (rc < 0) {
        char hex[16];
        std::snprintf(hex, sizeof(hex), "0x%04X", address);
        errmsg = "ioctl ECAT_IOCTL_SLAVE_REG_READ(" + std::string(hex) +
                 ") failed: " + std::string(std::strerror(saved_errno));
        return false;
    }
    return true;
}

/* 尝试读 nwords; 成功返回 true 且 out 为读到的数据 */
static bool try_sii_read_n(int master_index, uint16_t slave_position,
                           uint32_t nwords, std::vector<uint16_t> &out)
{
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) return false;
    std::vector<uint16_t> buf(nwords);
    ecat_ioctl_slave_sii_t s {};
    s.slave_position = slave_position;
    s.offset         = 0;
    s.nwords         = nwords;
    s.words          = buf.data();
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SII_READ, &s);
    ::close(fd);
    if (rc < 0) return false;
    buf.resize(s.nwords);
    out = std::move(buf);
    return true;
}

bool igh_sii_read_all(int master_index, uint16_t slave_position,
                      std::vector<uint16_t> &words, std::string &errmsg)
{
    /* 从站存在性检查: 区分「nwords 超限」(-EINVAL) 与「从站不存在」。 */
    {
        std::string path = dev_path(master_index);
        int fd = ::open(path.c_str(), O_RDWR);
        if (fd < 0) {
            errmsg = "open " + path + " failed: " + std::strerror(errno);
            return false;
        }
        ecat_ioctl_slave_state_t st{};
        st.slave_position = slave_position;
        bool ok = (::ioctl(fd, ECAT_IOCTL_SLAVE_STATE, &st) == 0);
        ::close(fd);
        if (!ok) {
            errmsg = "slave " + std::to_string(slave_position) + " does not exist";
            return false;
        }
    }

    /* 二分找最大可读 words (1..4096, 内核按 slave->sii_nwords 拒绝超限请求) */
    uint32_t lo = 1, hi = 4096;
    std::vector<uint16_t> best;
    while (lo < hi) {
        uint32_t mid = (lo + hi + 1) / 2;
        std::vector<uint16_t> got;
        if (try_sii_read_n(master_index, slave_position, mid, got)) {
            best = std::move(got);
            lo = mid;
        } else {
            hi = mid - 1;
        }
    }
    if (best.empty() && !try_sii_read_n(master_index, slave_position, lo, best)) {
        errmsg = "SII read failed (slave " + std::to_string(slave_position) + ")";
        return false;
    }
    words = std::move(best);
    return true;
}

bool igh_sii_write(int master_index, uint16_t slave_position,
                   const std::vector<uint16_t> &words, std::string &errmsg)
{
    if (words.empty() || words.size() > 8192) {
        errmsg = "SII words empty or too large";
        return false;
    }
    std::string path = dev_path(master_index);
    int fd = ::open(path.c_str(), O_RDWR);
    if (fd < 0) {
        errmsg = "open " + path + " failed: " + std::strerror(errno);
        return false;
    }

    /* 重新 open master 后, 内核需经 idle 线程重新扫描从站。
     * 若立即 ioctl, 会因 "Slave does not exist" 而失败 (烧录静默不生效)。
     * 先轮询从站状态等待其出现 (最长 ~10s)。 */
    ecat_ioctl_slave_state_t st{};
    st.slave_position = slave_position;
    bool ready = false;
    for (int i = 0; i < 50; i++) {
        if (::ioctl(fd, ECAT_IOCTL_SLAVE_STATE, &st) == 0) {
            ready = true;
            break;
        }
        ::usleep(200 * 1000);
    }
    if (!ready) {
        ::close(fd);
        errmsg = "slave " + std::to_string(slave_position) +
                 " not ready after master reopen (SII write aborted)";
        return false;
    }

    ecat_ioctl_slave_sii_t s {};
    s.slave_position = slave_position;
    s.offset         = 0;
    s.nwords         = (uint32_t)words.size();
    s.words          = const_cast<uint16_t *>(words.data());
    int rc = ::ioctl(fd, ECAT_IOCTL_SLAVE_SII_WRITE, &s);
    ::close(fd);
    if (rc < 0) {
        errmsg = "ioctl ECAT_IOCTL_SLAVE_SII_WRITE failed: " + std::string(std::strerror(errno));
        return false;
    }
    return true;
}

} // namespace ecat
