#include "BleLink.hpp"

#include "BluezLink.hpp"

namespace mf_blelink {

std::unique_ptr<MayaFlux::Core::ISerialLink> make_link(BleChannels channels)
{
#ifdef MAYAFLUX_PLATFORM_LINUX
    return std::make_unique<BluezLink>(std::move(channels));
#else
    (void)channels;
    return nullptr;
#endif
}

} // namespace mf_blelink
