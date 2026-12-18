--
-- mod-twow-item-level-scaling: Durable reservations and staging for live publication.
-- Apply after the world item_template schema and 002_scaled_item_variant.sql.
--

CREATE TABLE IF NOT EXISTS `mod_item_level_scaling_slot` (
    `entry` INT UNSIGNED NOT NULL,
    `assigned` TINYINT UNSIGNED NOT NULL DEFAULT 0,
    PRIMARY KEY (`entry`),
    KEY `idx_assigned` (`assigned`)
) ENGINE=InnoDB;

CREATE TABLE IF NOT EXISTS `mod_item_level_scaling_staged_item` LIKE `item_template`;
-- Turtle's stock item_template uses MyISAM with ROW_FORMAT=FIXED.
ALTER TABLE `mod_item_level_scaling_staged_item` ENGINE=InnoDB ROW_FORMAT=DYNAMIC;

CREATE TABLE IF NOT EXISTS `mod_item_level_scaling_staged_variant` LIKE `scaled_item_variant`;
ALTER TABLE `mod_item_level_scaling_staged_variant` ENGINE=InnoDB;
