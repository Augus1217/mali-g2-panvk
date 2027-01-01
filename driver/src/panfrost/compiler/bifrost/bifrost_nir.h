/*
 * Copyright (C) 2021 Collabora Ltd.
 * SPDX-License-Identifier: MIT
 */

#include <stdbool.h>
#include "nir.h"
#include "nir_builder.h"

bool bifrost_nir_lower_algebraic_late(nir_shader *shader, unsigned gpu_arch,
                                      bool is_kraid, unsigned isel2);
bool bifrost_nir_opt_boolean_bitwise(nir_shader *shader);

/* PAN_G2_IDVS_MERGE, bifrost_nir_g2_idvs.c */
bool g2_idvs_share(nir_shader *nir, unsigned *held);
bool g2_idvs_recompute(nir_shader *nir, unsigned save);

/* PAN_G2_SPILL bit 18, bifrost_nir_guarded_phi.c */
bool bifrost_nir_opt_guarded_phis(nir_shader *shader);
