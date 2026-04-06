#pragma once
#include <cstdint>

// ── APFS magic ────────────────────────────────────────────────────────────────
#define NX_MAGIC    0x4253584Eu
#define APFS_MAGIC  0x42535041u

// ── Object types ──────────────────────────────────────────────────────────────
#define OBJECT_TYPE_BTREE_NODE   0x00000003u
#define OBJECT_TYPE_OMAP         0x0000000Bu
#define OBJECT_TYPE_FSTREE       0x0000000Fu
#define OBJ_PHYSICAL             0x40000000u

// ── FS record types ───────────────────────────────────────────────────────────
#define APFS_TYPE_INODE          3u
#define APFS_TYPE_DIR_REC        4u
#define APFS_TYPE_FILE_EXTENT    8u

// ── Well-known inodes ─────────────────────────────────────────────────────────
#define APFS_ROOT_INO            2ULL

// ── File mode bits — prefixed to avoid conflicts with WinFsp / CRT headers ───
#define APFS_S_IFMT   0xF000u
#define APFS_S_IFREG  0x8000u
#define APFS_S_IFDIR  0x4000u
#define APFS_S_IFLNK  0xA000u

// ── Volume feature flags ──────────────────────────────────────────────────────
#define APFS_FEATURE_UNENCRYPTED 0x0000000000000001ULL

// ── B-tree node flags ─────────────────────────────────────────────────────────
#define BTNODE_ROOT          0x0001u
#define BTNODE_LEAF          0x0002u
#define BTNODE_FIXED_KV_SIZE 0x0004u

// ── Space manager device index ───────────────────────────────────────────────
#define SD_MAIN 0
#define SD_COUNT 2

#define NX_MAX_FILE_SYSTEMS 100

#pragma pack(push,1)

struct obj_phys_t {
    uint8_t  o_cksum[8];
    uint64_t o_oid;
    uint64_t o_xid;
    uint32_t o_type;
    uint32_t o_subtype;
};

struct nx_superblock_t {
    obj_phys_t nx_o;
    uint32_t   nx_magic;
    uint32_t   nx_block_size;
    uint64_t   nx_block_count;
    uint64_t   nx_features;
    uint64_t   nx_readonly_compatible_features;
    uint64_t   nx_incompatible_features;
    uint8_t    nx_uuid[16];
    uint64_t   nx_next_oid;
    uint64_t   nx_next_xid;
    uint32_t   nx_xp_desc_blocks;
    uint32_t   nx_xp_data_blocks;
    uint64_t   nx_xp_desc_base;
    uint64_t   nx_xp_data_base;
    uint32_t   nx_xp_desc_next;
    uint32_t   nx_xp_data_next;
    uint32_t   nx_xp_desc_index;
    uint32_t   nx_xp_desc_len;
    uint32_t   nx_xp_data_index;
    uint32_t   nx_xp_data_len;
    uint64_t   nx_spaceman_oid;
    uint64_t   nx_omap_oid;
    uint64_t   nx_reaper_oid;
    uint32_t   nx_test_type;
    uint32_t   nx_max_file_systems;
    uint64_t   nx_fs_oid[NX_MAX_FILE_SYSTEMS];
};

struct omap_key_t { uint64_t ok_oid; uint64_t ok_xid; };
struct omap_val_t { uint32_t ov_flags; uint32_t ov_size; uint64_t ov_paddr; };

struct kvoff_t { uint16_t k; uint16_t v; };

struct btree_node_phys_t {
    obj_phys_t o;
    uint16_t   btn_flags;
    uint16_t   btn_level;
    uint32_t   btn_nkeys;
    uint16_t   btn_table_space_off;
    uint16_t   btn_table_space_len;
    uint16_t   btn_free_space_off;
    uint16_t   btn_free_space_len;
    uint16_t   btn_key_free_list_off;
    uint16_t   btn_key_free_list_len;
    uint16_t   btn_val_free_list_off;
    uint16_t   btn_val_free_list_len;
};
// btree_info footer appended to root-leaf nodes (40 bytes)
struct btree_info_t {
    uint32_t bt_fixed_kv_size;
    uint32_t bt_reserved1;
    uint64_t bt_key_count;
    uint64_t bt_node_count;
    uint32_t bt_flags;
    uint32_t bt_reserved2;
    uint64_t bt_longest_key;
    uint64_t bt_longest_val;
};

struct apfs_superblock_t {
    obj_phys_t apfs_o;
    uint32_t   apfs_magic;
    uint32_t   apfs_fs_index;
    uint64_t   apfs_features;
    uint64_t   apfs_readonly_compatible_features;
    uint64_t   apfs_incompatible_features;
    uint64_t   apfs_unmount_time;
    uint64_t   apfs_fs_reserve_block_count;
    uint64_t   apfs_fs_quota_block_count;
    uint64_t   apfs_fs_alloc_count;
    uint8_t    apfs_meta_crypto[96];
    uint32_t   apfs_root_tree_type;
    uint32_t   apfs_extentref_tree_type;
    uint32_t   apfs_snap_meta_tree_type;
    uint64_t   apfs_omap_oid;
    uint64_t   apfs_root_tree_oid;
    uint64_t   apfs_extentref_tree_oid;
    uint64_t   apfs_snap_meta_tree_oid;
    uint64_t   apfs_revert_to_xid;
    uint64_t   apfs_revert_to_sblock_oid;
    uint64_t   apfs_next_obj_id;
    uint64_t   apfs_num_files;
    uint64_t   apfs_num_directories;
    uint64_t   apfs_num_symlinks;
    uint64_t   apfs_num_other_fsobjects;
    uint64_t   apfs_num_snapshots;
    uint64_t   apfs_total_blocks_alloced;
    uint64_t   apfs_total_blocks_freed;
    uint8_t    apfs_vol_uuid[16];
    uint64_t   apfs_last_mod_time;
    uint64_t   apfs_fs_flags;
    uint8_t    apfs_formatted_by[48];
    uint8_t    apfs_modified_by[8][48];
    uint8_t    apfs_volname[256];
    uint32_t   apfs_next_doc_id;
    uint16_t   apfs_role;
    uint16_t   reserved;
    uint64_t   apfs_root_to_xid;
    uint64_t   apfs_er_state_oid;
};

struct j_inode_val_t {
    uint64_t parent_id;
    uint64_t private_id;
    uint64_t create_time;
    uint64_t mod_time;
    uint64_t change_time;
    uint64_t access_time;
    uint64_t internal_flags;
    union { int32_t nchildren; int32_t nlink; };
    uint32_t default_protection_class;
    uint32_t write_generation_counter;
    uint32_t bsd_flags;
    uint32_t owner;
    uint32_t group;
    uint16_t mode;
    uint16_t pad1;
    uint64_t uncompressed_size;
    // xfields follow (variable); we write zero xfields
};

struct j_drec_hashed_key_t {
    uint64_t hdr;
    uint32_t name_len_and_hash; // hash<<10 | len_with_nul
    char     name[1];
};

struct j_file_extent_key_t { uint64_t hdr; uint64_t logical_addr; };
struct j_file_extent_val_t { uint64_t len_and_flags; uint64_t phys_block_num; uint64_t crypto_id; };

// Space manager (minimal fields we need)
struct spaceman_device_t {
    uint64_t sm_block_count;
    uint64_t sm_chunk_count;
    uint32_t sm_cib_count;
    uint32_t sm_cab_count;
    uint64_t sm_free_count;
    uint32_t sm_addr_offset;
    uint32_t sm_reserved;
    uint64_t sm_reserved2;
};
struct spaceman_free_queue_t { uint64_t count; uint64_t tree_oid; uint64_t oldest_xid; };
struct spaceman_phys_t {
    obj_phys_t         sm_o;
    uint32_t           sm_block_size;
    uint32_t           sm_blocks_per_chunk;
    uint32_t           sm_chunks_per_cib;
    uint32_t           sm_cibs_per_cab;
    spaceman_device_t  sm_dev[SD_COUNT];
    uint32_t           sm_flags;
    uint32_t           sm_ip_bm_tx_multiplier;
    uint64_t           sm_ip_block_count;
    uint32_t           sm_ip_bm_size_in_blocks;
    uint32_t           sm_ip_bm_block_count;
    uint64_t           sm_ip_bm_base;
    uint64_t           sm_ip_base;
    uint64_t           sm_fs_reserve_block_count;
    uint64_t           sm_fs_reserve_alloc_count;
    spaceman_free_queue_t sm_fq[3];
    uint16_t           sm_ip_bm_free_head;
    uint16_t           sm_ip_bm_free_tail;
    uint32_t           sm_ip_bm_xid_offset;
    uint32_t           sm_ip_bitmap_offset;
    uint32_t           sm_ip_bm_free_next_offset;
    uint32_t           sm_version;
    uint32_t           sm_struct_size;
};
struct chunk_info_t {
    uint64_t ci_xid;
    uint64_t ci_addr;
    uint32_t ci_block_count;
    uint32_t ci_free_count;
    uint64_t ci_bitmap_addr;
};
struct chunk_info_block_t {
    obj_phys_t   cib_o;
    uint32_t     cib_index;
    uint32_t     cib_chunk_info_count;
    chunk_info_t cib_chunk_info[1];
};

#pragma pack(pop)

// ── Key helpers ───────────────────────────────────────────────────────────────
inline uint8_t  apfs_key_type(uint64_t hdr) { return static_cast<uint8_t>(hdr >> 60); }
inline uint64_t apfs_key_oid (uint64_t hdr) { return hdr & 0x0FFFFFFFFFFFFFFFull; }
inline uint64_t apfs_make_hdr(uint64_t oid, uint8_t type) {
    return (static_cast<uint64_t>(type) << 60) | oid;
}
inline uint32_t drec_name_len(uint32_t nlh) { return nlh & 0x3FFu; }
inline uint32_t make_drec_nlh(uint32_t len_with_nul, uint32_t hash) {
    return ((hash & 0x3FFFFFu) << 10) | (len_with_nul & 0x3FFu);
}
