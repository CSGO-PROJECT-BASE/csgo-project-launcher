// GENERATED FILE -- DO NOT EDIT.
//
// Produced by tools/generate_bridge_types.py from:
//   src/bridge_commands.cpp                       (what is actually sent)
//   include/csgo_project/inventory_manager.hpp (the field types)
//
// Regenerate with:  python tools/generate_bridge_types.py
// Verify with:      python tools/generate_bridge_types.py --check

/** cs::InventoryManager::BackendMode, as serialised by backend_mode_name(). */
export type BackendMode = 'host-database' | 'remote-service' | 'disabled';

/**
 * cs::InventoryManager::Status -- the launcher's own connection state.
 *
 * Deliberately not on the wire: steamPersonaName, displayNameChosen, adminPerms, gcVoucher.
 */
export interface HostStatus {
  steamDetected: boolean; // bool
  steamRunning: boolean; // bool
  databaseConnected: boolean; // bool
  schemaReady: boolean; // bool
  backendMode: BackendMode; // cs::InventoryManager::BackendMode
  steamId64: string; // uint64 -- string on the wire, JS numbers lose precision
  personaName: string; // std::string
  inventoryVersion: number; // int
  message: string; // std::string
  isAdmin: boolean; // bool
  adminNeedsProof: boolean; // bool
}
