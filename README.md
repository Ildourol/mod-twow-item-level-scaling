# Item Level Scaling

Adapts eligible dungeon and raid drops to encounter or party level. Loaded variants can drop immediately. Newly generated variants are persisted for a later startup, while loot uses the original item until a variant is ready.

## Install

1. Place this repository at `modules/mod-twow-item-level-scaling` in your `tortoise-wow` source tree. Select static linkage with `-DMODULE_MOD_TWOW_ITEM_LEVEL_SCALING=static` in your normal server build.
2. Install [the configuration template](conf/mod-twow-item-level-scaling.conf.dist) as `modules/mod-twow-item-level-scaling.conf` beside your active world server configuration. Review its defaults before startup.
3. Back up the affected database. Apply the relevant [SQL files](data/sql) in filename order to the World database if you manage module SQL manually. If you use the core module updater, include this module and verify the migrations in the startup log.
4. Deploy the rebuilt world server and start it after completing the database and configuration setup.

## Use

Use `.itemscaling status` for diagnostics and `.itemscaling preview <itemId> <targetLevel>` to inspect the result. Configure level calculation, eligible loot and bot participation in the template.

Review the bundled storage-engine SQL before applying it. It converts `item_template` to InnoDB. `ItemScaling.RealPlayersOnly` controls whether headless bots count toward party-based scaling.

## License

This module is licensed under the **GNU General Public License v2 or later (`GPL-2.0-or-later`)**, matching `Ildourol/core`. See [LICENSE](LICENSE) for the full text.
