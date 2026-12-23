#include "core/bus.h"

#include <algorithm>
#include <cstring>
#include <stdexcept>
#include <string>

namespace vitaemu {

void Bus::insert(Region region) {
    if (region.size == 0)
        throw std::logic_error(std::string("mapping ") + region.name + " is empty");
    if (std::uint64_t{region.base} + region.size > 0x1'0000'0000ull)
        throw std::logic_error(std::string("mapping ") + region.name + " runs past the end of the address space");
    for (const Region& r : regions_)
        if (region.base < std::uint64_t{r.base} + r.size && r.base < std::uint64_t{region.base} + region.size)
            throw std::logic_error(std::string("mapping ") + region.name + " overlaps " + r.name);
    regions_.insert(std::upper_bound(regions_.begin(), regions_.end(), region,
                                     [](const Region& a, const Region& b) { return a.base < b.base; }),
                    std::move(region));
}

void Bus::map_ram(Addr base, std::shared_ptr<Ram> ram, std::size_t ram_offset, std::size_t size, const char* name) {
    if (!ram || ram_offset > ram->bytes().size() || size > ram->bytes().size() - ram_offset)
        throw std::logic_error(std::string("mapping ") + name + " is not inside its RAM");
    Region region;
    region.base = base;
    region.size = size;
    region.ram = std::move(ram);
    region.ram_offset = ram_offset;
    region.name = name;
    insert(std::move(region));
}

void Bus::map_device(Addr base, Addr size, std::shared_ptr<Device> device) {
    if (!device)
        throw std::logic_error("mapping a null device");
    Region region;
    region.base = base;
    region.size = size;
    region.name = device->name();
    region.device = std::move(device);
    insert(std::move(region));
}

const Bus::Region* Bus::find(Addr addr, std::uint64_t size) const {
    auto it = std::upper_bound(regions_.begin(), regions_.end(), addr,
                               [](Addr a, const Region& r) { return a < r.base; });
    if (it == regions_.begin())
        return nullptr;
    --it;
    if (std::uint64_t{addr} + size > std::uint64_t{it->base} + it->size)
        return nullptr;
    return &*it;
}

bool Bus::read(Addr addr, unsigned size, std::uint32_t& value, BusFault* fault) {
    const Region* r = (size == 1 || size == 2 || size == 4) ? find(addr, size) : nullptr;
    if (r && r->ram) {
        const std::uint8_t* p = r->ram->bytes().data() + r->ram_offset + (addr - r->base);
        std::uint32_t v = 0;
        for (unsigned i = 0; i < size; i++)
            v |= std::uint32_t{p[i]} << (8 * i);
        value = v;
        return true;
    }
    if (r) {
        try {
            const std::uint32_t v = r->device->read(addr - r->base, size);
            value = size == 4 ? v : v & ((1u << (8 * size)) - 1);
            if (observer_)
                observer_->on_access(pc_, addr, size, false, value);
            return true;
        } catch (const UnmappedOffset&) {
        }
    }
    if (fault)
        *fault = BusFault{addr, size, Access::Read};
    return false;
}

bool Bus::write(Addr addr, unsigned size, std::uint32_t value, BusFault* fault) {
    const Region* r = (size == 1 || size == 2 || size == 4) ? find(addr, size) : nullptr;
    if (r && r->ram) {
        std::uint8_t* p = r->ram->bytes().data() + r->ram_offset + (addr - r->base);
        for (unsigned i = 0; i < size; i++)
            p[i] = static_cast<std::uint8_t>(value >> (8 * i));
        return true;
    }
    if (r) {
        if (size != 4)
            value &= (1u << (8 * size)) - 1;
        try {
            r->device->write(addr - r->base, size, value);
            if (observer_)
                observer_->on_access(pc_, addr, size, true, value);
            return true;
        } catch (const UnmappedOffset&) {
        }
    }
    if (fault)
        *fault = BusFault{addr, size, Access::Write};
    return false;
}

std::uint8_t* Bus::ram(Addr addr, std::size_t size) {
    const Region* r = find(addr, size);
    return r && r->ram ? r->ram->bytes().data() + r->ram_offset + (addr - r->base) : nullptr;
}

bool Bus::read_block(Addr addr, std::span<std::uint8_t> out) const {
    if (out.empty())
        return true;
    const Region* r = find(addr, out.size());
    if (!r || !r->ram)
        return false;
    std::memcpy(out.data(), r->ram->bytes().data() + r->ram_offset + (addr - r->base), out.size());
    return true;
}

bool Bus::write_block(Addr addr, ByteSpan data) {
    if (data.empty())
        return true;
    const Region* r = find(addr, data.size());
    if (!r || !r->ram)
        return false;
    std::memcpy(r->ram->bytes().data() + r->ram_offset + (addr - r->base), data.data(), data.size());
    return true;
}

const char* Bus::region_name(Addr addr) const {
    const Region* r = find(addr, 1);
    return r ? r->name : "unmapped";
}

}  // namespace vitaemu
