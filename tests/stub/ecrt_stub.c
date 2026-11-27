/* SPDX-License-Identifier: GPL-2.0-or-later
 * Copyright (C) 2026 ecat-gateway contributors
 *
 * Link-time stub of the IgH EtherCAT master userspace library (libethercat).
 *
 * Purpose: build and test ecatd on machines that have neither the IgH master
 * library nor any EtherCAT hardware (developer laptops, CI runners).
 *
 * Behaviour: ecrt_request_master() succeeds but reports an empty bus, so the
 * gateway starts, serves the Web UI / REST API, and refuses to activate the
 * master exactly like on a board with no slaves connected. Point the build at
 * this stub with -DECAT_IGH_STUB=ON; NEVER deploy a stub build on a real bus.
 */
#include "ecrt.h"

#include <stdlib.h>
#include <string.h>

struct ec_master {
    unsigned int index;
    int          active;
};

struct ec_slave_config {
    int unused;
};

struct ec_domain {
    unsigned char data[4096];
};

ec_master_t *ecrt_request_master(unsigned int master_index)
{
    struct ec_master *master = (struct ec_master *)calloc(1, sizeof(*master));
    if (master) master->index = master_index;
    return (ec_master_t *)master;
}

void ecrt_release_master(ec_master_t *master)
{
    free(master);
}

int ecrt_master(ec_master_t *master, ec_master_info_t *master_info)
{
    (void)master;
    if (!master_info) return -1;
    memset(master_info, 0, sizeof(*master_info));
    master_info->slave_count = 0;
    master_info->link_up     = 0;
    return 0;
}

int ecrt_master_state(const ec_master_t *master, ec_master_state_t *state)
{
    (void)master;
    if (!state) return -1;
    memset(state, 0, sizeof(*state));
    state->slaves_responding = 0;
    state->link_up           = 0;
    return 0;
}

int ecrt_master_get_slave(ec_master_t *master, uint16_t slave_position,
                          ec_slave_info_t *slave_info)
{
    (void)master;
    (void)slave_position;
    (void)slave_info;
    return -1;  /* the stub bus has no slaves */
}

ec_slave_config_t *ecrt_master_slave_config(ec_master_t *master, uint16_t alias,
                                            uint16_t position, uint32_t vendor_id,
                                            uint32_t product_code)
{
    (void)master;
    (void)alias;
    (void)position;
    (void)vendor_id;
    (void)product_code;
    return NULL;
}

int ecrt_master_get_sync_manager(ec_master_t *master, uint16_t slave_position,
                                 uint8_t sync_index, ec_sync_info_t *sync)
{
    (void)master;
    (void)slave_position;
    (void)sync_index;
    (void)sync;
    return -1;
}

int ecrt_master_get_pdo(ec_master_t *master, uint16_t slave_position,
                        uint8_t sync_index, uint16_t pos, ec_pdo_info_t *pdo)
{
    (void)master;
    (void)slave_position;
    (void)sync_index;
    (void)pos;
    (void)pdo;
    return -1;
}

int ecrt_master_get_pdo_entry(ec_master_t *master, uint16_t slave_position,
                              uint8_t sync_index, uint16_t pdo_pos,
                              uint16_t entry_pos, ec_pdo_entry_info_t *entry)
{
    (void)master;
    (void)slave_position;
    (void)sync_index;
    (void)pdo_pos;
    (void)entry_pos;
    (void)entry;
    return -1;
}

int ecrt_slave_config_pdos(ec_slave_config_t *sc, unsigned int n_syncs,
                           const ec_sync_info_t syncs[])
{
    (void)sc;
    (void)n_syncs;
    (void)syncs;
    return 0;
}

ec_domain_t *ecrt_master_create_domain(ec_master_t *master)
{
    (void)master;
    return (ec_domain_t *)calloc(1, sizeof(struct ec_domain));
}

uint8_t *ecrt_domain_data(const ec_domain_t *domain)
{
    struct ec_domain *d = (struct ec_domain *)domain;
    return d ? d->data : NULL;
}

size_t ecrt_domain_size(const ec_domain_t *domain)
{
    (void)domain;
    return sizeof(struct ec_domain);
}

int ecrt_slave_config_reg_pdo_entry(ec_slave_config_t *sc,
                                    uint16_t entry_index, uint8_t entry_subindex,
                                    ec_domain_t *domain, unsigned int *bit_position)
{
    (void)sc;
    (void)entry_index;
    (void)entry_subindex;
    (void)domain;
    if (bit_position) *bit_position = 0;
    return -1;
}

int ecrt_slave_config_dc(ec_slave_config_t *sc, uint16_t assign_activate,
                         uint32_t sync0_cycle, int32_t sync0_shift,
                         uint32_t sync1_cycle, int32_t sync1_shift)
{
    (void)sc;
    (void)assign_activate;
    (void)sync0_cycle;
    (void)sync0_shift;
    (void)sync1_cycle;
    (void)sync1_shift;
    return 0;
}

int ecrt_slave_config_watchdog(ec_slave_config_t *sc, uint16_t watchdog_divider,
                               uint16_t watchdog_intervals)
{
    (void)sc;
    (void)watchdog_divider;
    (void)watchdog_intervals;
    return 0;
}

int ecrt_master_activate(ec_master_t *master)
{
    if (master) ((struct ec_master *)master)->active = 1;
    return 0;
}

int ecrt_master_deactivate(ec_master_t *master)
{
    if (master) ((struct ec_master *)master)->active = 0;
    return 0;
}

int ecrt_master_receive(ec_master_t *master)
{
    (void)master;
    return 0;
}

int ecrt_master_send(ec_master_t *master)
{
    (void)master;
    return 0;
}

int ecrt_master_application_time(ec_master_t *master, uint64_t app_time)
{
    (void)master;
    (void)app_time;
    return 0;
}

int ecrt_master_sync_reference_clock(ec_master_t *master)
{
    (void)master;
    return 0;
}

int ecrt_master_sync_slave_clocks(ec_master_t *master)
{
    (void)master;
    return 0;
}

int ecrt_domain_process(ec_domain_t *domain)
{
    (void)domain;
    return 0;
}

int ecrt_domain_queue(ec_domain_t *domain)
{
    (void)domain;
    return 0;
}
