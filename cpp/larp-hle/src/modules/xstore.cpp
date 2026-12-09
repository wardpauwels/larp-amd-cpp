#include "larp/hle/modules/xstore.hpp"

#include <array>
#include <cstring>

#include "larp/core/logging.hpp"
#include "larp/hle/modules/xasync.hpp"
#include "larp/hle/modules/xpackage.hpp"
#include "larp/hle/runtime.hpp"

namespace larp::hle::xstore {
namespace {

using namespace xgameruntime;
using xasync::AsyncBlock;
using This = const Object*;
using Handle = const void*;

constexpr Guid PROVIDER{0x0dd112ac, 0x7c24, 0x448c, {0xb9, 0x2b, 0x39, 0x60, 0xfb, 0x5b, 0xd3, 0x0c}};
constexpr Guid IID_2026{0xb09d803c, 0x2414, 0x4a05, {0x82, 0xc6, 0x66, 0xdf, 0xdc, 0x9e, 0x9a, 0x44}};
constexpr Guid DURABLES_IID{0x2d42fea5, 0xe71d, 0x4b76, {0x97, 0xcd, 0xc5, 0x0a, 0xfb, 0xb3, 0xae, 0x5d}};
constexpr std::string_view TARGET = "larp_hle::modules::xstore";

// Distinct addresses identify fixed handles and async result types.
enum Marker { Context, Query, Valid, Invalid, Failed, QueryCall, LicenseCall, GameLicenseCall, MarkerCount };
const std::uint8_t markers[MarkerCount]{};
Handle handle(Marker marker) { return &markers[marker]; }

HRESULT offline(AsyncBlock* block, std::string_view what) {
    core::logging::debug(TARGET, {core::logging::field("what", what)}, "store call: offline");
    return xasync::finished(block, handle(Failed), NETWORK_ERROR);
}

HRESULT status(This, AsyncBlock* block) { return xasync::XAsyncGetStatus(block, false); }
HRESULT size_status(This self, AsyncBlock* block, std::size_t*) { return status(self, block); }
HRESULT string_status(This self, AsyncBlock* block, std::size_t, char*) { return status(self, block); }
HRESULT count_status(This self, AsyncBlock* block, std::uint32_t*) { return status(self, block); }
HRESULT array_status(This self, AsyncBlock* block, std::uint32_t, void*) { return status(self, block); }

HRESULT create_context(This, Handle, Handle* out) { return put(out, handle(Context)); }
void close(This, Handle) {}

HRESULT associated_products_async(This, Handle, std::uint32_t, std::uint32_t, AsyncBlock* block) {
    return offline(block, "associated products");
}

HRESULT entitled_products_async(This, Handle, std::uint32_t, std::uint32_t, AsyncBlock* block) {
    return xasync::finished_with(block, handle(QueryCall), xasync::bytes(handle(Query)));
}

HRESULT query_result(This, AsyncBlock* block, Handle* out) {
    return xasync::result(block, handle(QueryCall), out);
}

HRESULT enumerate_products(This, Handle, void*, const void*) { return S_OK; }
bool has_more_pages(This, Handle) { return false; }
HRESULT next_page_async(This, Handle, AsyncBlock* block) {
    return xasync::finished(block, handle(QueryCall), E_ILLEGAL_METHOD_CALL);
}

HRESULT license_for(bool owned, AsyncBlock* block) {
    return xasync::finished_with(block, handle(LicenseCall), xasync::bytes(handle(owned ? Valid : Invalid)));
}

HRESULT license_for_package_async(This, Handle, const char* package, AsyncBlock* block) {
    const auto id = text(package);
    return license_for(id && *id == xpackage::identifier(), block);
}

HRESULT license_for_durables_async(This, Handle, const char* id, AsyncBlock* block) {
    core::logging::debug(TARGET, {core::logging::field("store_id", text(id).value_or(""))}, "store: durable not owned");
    return license_for(false, block);
}

HRESULT license_result(This, AsyncBlock* block, Handle* out) {
    return xasync::result(block, handle(LicenseCall), out);
}

bool is_license_valid(This, Handle license) { return license == handle(Valid); }

struct GameLicense {
    std::array<std::uint8_t, 18> sku_store_id;
    bool is_active;
    bool is_trial_owned_by_this_user;
    bool is_disc_license;
    bool is_trial;
    std::uint16_t reserved;
    std::uint32_t trial_seconds_remaining;
    std::array<std::uint8_t, 64> trial_unique_id;
    std::uint32_t reserved2;
    std::int64_t expiration;
};

static_assert(sizeof(GameLicense) == 104);
static_assert(offsetof(GameLicense, expiration) == 96);

HRESULT game_license_async(This, Handle, AsyncBlock* block) {
    GameLicense license{};
    const auto sku = runtime::title().store_id + "/0010";
    std::memcpy(license.sku_store_id.data(), sku.data(), std::min(sku.size(), license.sku_store_id.size() - 1));
    license.is_active = true;
    return xasync::finished_with(block, handle(GameLicenseCall), xasync::bytes(license));
}

HRESULT game_license_result(This, AsyncBlock* block, GameLicense* out) {
    return xasync::result(block, handle(GameLicenseCall), out);
}

HRESULT consumable_balance_async(This, Handle, const char*, AsyncBlock* block) {
    return offline(block, "consumable balance");
}
HRESULT report_fulfillment_async(This, Handle, const char*, std::uint32_t, const void*, AsyncBlock* block) {
    return offline(block, "consumable fulfillment");
}
HRESULT user_id_async(This, Handle, const char*, const char*, AsyncBlock* block) {
    return offline(block, "user store id");
}
HRESULT purchase_ui_async(This, Handle, const char*, const char*, const char*, AsyncBlock* block) {
    return offline(block, "purchase page");
}
HRESULT product_page_ui_async(This, Handle, const char*, AsyncBlock* block) {
    return offline(block, "product page");
}
HRESULT redeem_ui_async(This, Handle, const char*, const char* const*, std::size_t, bool, AsyncBlock* block) {
    return offline(block, "redeem page");
}
HRESULT updates_async(This, Handle, AsyncBlock* block) { return offline(block, "update check"); }
HRESULT install_async(This, Handle, const char* const*, std::size_t, AsyncBlock* block) {
    return offline(block, "package download");
}

HRESULT package_identifier(This, const char* store_id, std::size_t size, std::uint8_t* buffer) {
    const auto title = runtime::title();
    const auto id = text(store_id);
    if (!title.store_id.empty() && id && *id == title.store_id) {
        return put_string(xpackage::identifier(), size, buffer, nullptr);
    }
    return xpackage::NO_PACKAGE;
}

HRESULT register_change(This, Handle, const void*, void*, const void*, std::uint64_t* out) {
    return put(out, token());
}

bool unregister(This, Handle, std::uint64_t, bool) { return true; }

const Methods<76> VTABLE = {{
    slot(&missing<0>), 
    slot(&add_ref), 
    slot(&add_ref), 
    slot(&create_context), // 0x18
    slot(&close), // 0x20
    slot(&associated_products_async), // 0x28
    slot(&query_result), // 0x30
    slot(&missing<7>), // 0x38 products by id
    slot(&missing<8>), // 0x40
    slot(&entitled_products_async), // 0x48
    slot(&query_result), // 0x50
    slot(&missing<11>), // 0x58 product for the game
    slot(&missing<12>), // 0x60
    slot(&missing<13>), // 0x68 product for a package
    slot(&missing<14>), // 0x70
    slot(&enumerate_products), // 0x78
    slot(&has_more_pages), // 0x80
    slot(&next_page_async), // 0x88
    slot(&query_result), // 0x90
    slot(&close), // 0x98 a product query
    slot(&license_for_package_async), // 0xa0
    slot(&license_result), // 0xa8
    slot(&is_license_valid), // 0xb0
    slot(&close), // 0xb8 a licence
    slot(&missing<24>), // 0xc0 can acquire for store id
    slot(&missing<25>), // 0xc8
    slot(&missing<26>), // 0xd0 can acquire for package
    slot(&missing<27>), // 0xd8
    slot(&game_license_async), // 0xe0
    slot(&game_license_result), // 0xe8
    slot(&missing<30>), // 0xf0 add-on licences
    slot(&missing<31>), // 0xf8
    slot(&missing<32>), // 0x100
    slot(&consumable_balance_async), // 0x108
    slot(&status), // 0x110
    slot(&report_fulfillment_async), // 0x118
    slot(&missing<36>), // 0x120
    slot(&user_id_async), // 0x128 collections id
    slot(&size_status), // 0x130
    slot(&string_status), // 0x138
    slot(&user_id_async), // 0x140 purchase id
    slot(&size_status), // 0x148
    slot(&string_status), // 0x150
    slot(&missing<43>), // 0x158 licence token
    slot(&missing<44>), // 0x160
    slot(&missing<45>), // 0x168
    slot(&missing<46>), // 0x170
    slot(&missing<47>), // 0x178
    slot(&missing<48>), // 0x180
    slot(&purchase_ui_async), // 0x188
    slot(&missing<50>), // 0x190
    slot(&missing<51>), // 0x198 rate and review
    slot(&missing<52>), // 0x1a0
    slot(&redeem_ui_async), // 0x1a8
    slot(&missing<54>), // 0x1b0
    slot(&updates_async), // 0x1b8
    slot(&count_status), // 0x1c0
    slot(&array_status), // 0x1c8
    slot(&missing<58>), // 0x1d0 download updates
    slot(&missing<59>), // 0x1d8
    slot(&install_async), // 0x1e0 updates
    slot(&status), // 0x1e8
    slot(&install_async), // 0x1f0 packages by store id
    slot(&count_status), // 0x1f8
    slot(&array_status), // 0x200
    slot(&package_identifier), // 0x208
    slot(&register_change), // 0x210 game licence changed
    slot(&unregister), // 0x218
    slot(&register_change), // 0x220 package licence lost
    slot(&unregister), // 0x228
    slot(&missing<70>), // 0x230
    slot(&license_for_durables_async), // 0x238
    slot(&license_result), // 0x240
    slot(&missing<73>), // 0x248 associated products page
    slot(&missing<74>), // 0x250
    slot(&product_page_ui_async), // 0x258
}};
const Object OBJECT{VTABLE.slots, "store"};
const Interface LIST[] = {{PROVIDER, IID_2026, &OBJECT}, {PROVIDER, DURABLES_IID, &OBJECT}};

} // namespace

const std::span<const xgameruntime::Interface> INTERFACES(LIST);

} // namespace larp::hle::xstore
