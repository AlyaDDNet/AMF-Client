#ifndef ENGINE_CLIENT_CLIENT_IDENTITY_H
#define ENGINE_CLIENT_CLIENT_IDENTITY_H

#include <array>

namespace AmfClientIdentity
{
enum class EAnnouncement
{
	AMF,
};

inline constexpr std::array<EAnnouncement, 1> Announcements = {EAnnouncement::AMF};
}

#endif // ENGINE_CLIENT_CLIENT_IDENTITY_H
