/* nx_install.h -- one-time Switch SD game-data installer (staged TAR parts). */
#pragma once

#ifdef __SWITCH__

#ifdef __cplusplus
extern "C" {
#endif

/* Unpack <NX_INSTALL_DIR>/ps3game_NN.tar into NX_GAME_DIR/PS3_GAME on first
 * run when <NX_INSTALL_DIR>/READY is present. Returns 0 when the game tree is
 * ready (including "nothing staged"), negative on an extraction failure. */
int nx_dod3_install_run(void);

#ifdef __cplusplus
}
#endif

#endif /* __SWITCH__ */
