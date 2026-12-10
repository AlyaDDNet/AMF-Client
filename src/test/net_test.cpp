#include <base/mem.h>
#include <base/net.h>
#include <base/secure.h>

#include <gtest/gtest.h>

#include <chrono>

using namespace std::chrono_literals;

TEST(Net, Ipv4AndIpv6Work)
{
	NETADDR Bindaddr = {};
	NETSOCKET Socket1;
	NETSOCKET Socket2;

	Bindaddr.type = NETTYPE_IPV4 | NETTYPE_IPV6;
	Socket2 = net_udp_create(Bindaddr);
	do
	{
		Bindaddr.port = secure_rand_below(65535 - 1024) + 1024;
	} while(!(Socket1 = net_udp_create(Bindaddr)));

	NETADDR LocalhostV4;
	NETADDR LocalhostV6;
	NETADDR TargetV4;
	NETADDR TargetV6;
	ASSERT_FALSE(net_addr_from_str(&LocalhostV4, "127.0.0.1"));
	ASSERT_FALSE(net_addr_from_str(&LocalhostV6, "[::1]"));
	TargetV4 = LocalhostV4;
	TargetV6 = LocalhostV6;
	TargetV4.port = Bindaddr.port;
	TargetV6.port = Bindaddr.port;

	NETADDR Addr;
	unsigned char *pData;

	EXPECT_EQ(net_udp_send(Socket2, &TargetV4, "abc", 3), 3);

	EXPECT_EQ(net_socket_read_wait(Socket1, 10s), 1);
	ASSERT_EQ(net_udp_recv(Socket1, &Addr, &pData), 3);
	Addr.port = 0;
	EXPECT_EQ(Addr, LocalhostV4);
	EXPECT_EQ(mem_comp(pData, "abc", 3), 0);

	EXPECT_EQ(net_udp_send(Socket2, &TargetV6, "def", 3), 3);

	EXPECT_EQ(net_socket_read_wait(Socket1, 10s), 1);
	ASSERT_EQ(net_udp_recv(Socket1, &Addr, &pData), 3);
	Addr.port = 0;
	EXPECT_EQ(Addr, LocalhostV6);
	EXPECT_EQ(mem_comp(pData, "def", 3), 0);

	net_udp_close(Socket1);
	net_udp_close(Socket2);
}

TEST(Net, UdpAddressInUseRejectsPartialDualStackSocketAndClosesIpv6)
{
	NETADDR Ipv4Bindaddr = {};
	Ipv4Bindaddr.type = NETTYPE_IPV4;
	NETSOCKET Ipv4Owner = nullptr;
	for(int Attempt = 0; Attempt < 64 && Ipv4Owner == nullptr; ++Attempt)
	{
		Ipv4Bindaddr.port = secure_rand_below(65535 - 1024) + 1024;
		Ipv4Owner = net_udp_create(Ipv4Bindaddr);
	}
	ASSERT_NE(Ipv4Owner, nullptr);

	NETADDR DualBindaddr = Ipv4Bindaddr;
	DualBindaddr.type = NETTYPE_IPV4 | NETTYPE_IPV6;
	NETSOCKET DualSocket = net_udp_create(DualBindaddr);
	EXPECT_EQ(DualSocket, nullptr);
	if(DualSocket != nullptr)
		net_udp_close(DualSocket);

	NETADDR Ipv6Bindaddr = Ipv4Bindaddr;
	Ipv6Bindaddr.type = NETTYPE_IPV6;
	NETSOCKET Ipv6Probe = net_udp_create(Ipv6Bindaddr);
	EXPECT_NE(Ipv6Probe, nullptr);
	if(Ipv6Probe != nullptr)
		net_udp_close(Ipv6Probe);

	net_udp_close(Ipv4Owner);
}

TEST(Net, TcpAddressInUseRejectsPartialDualStackSocketAndClosesIpv6)
{
	NETADDR Ipv4Bindaddr = {};
	Ipv4Bindaddr.type = NETTYPE_IPV4;
	NETSOCKET Ipv4Owner = nullptr;
	for(int Attempt = 0; Attempt < 64 && Ipv4Owner == nullptr; ++Attempt)
	{
		Ipv4Bindaddr.port = secure_rand_below(65535 - 1024) + 1024;
		Ipv4Owner = net_tcp_create(Ipv4Bindaddr);
	}
	if(Ipv4Owner == nullptr)
		GTEST_SKIP() << "could not reserve an IPv4 TCP port for the regression test";
	if(net_tcp_listen(Ipv4Owner, 1) != 0)
	{
		net_tcp_close(Ipv4Owner);
		GTEST_SKIP() << "could not listen on the reserved IPv4 TCP port";
	}

	NETADDR DualBindaddr = Ipv4Bindaddr;
	DualBindaddr.type = NETTYPE_IPV4 | NETTYPE_IPV6;
	NETSOCKET DualSocket = net_tcp_create(DualBindaddr);
	EXPECT_EQ(DualSocket, nullptr);
	if(DualSocket != nullptr)
		net_tcp_close(DualSocket);

	NETADDR Ipv6Bindaddr = Ipv4Bindaddr;
	Ipv6Bindaddr.type = NETTYPE_IPV6;
	NETSOCKET Ipv6Probe = net_tcp_create(Ipv6Bindaddr);
	EXPECT_NE(Ipv6Probe, nullptr);
	if(Ipv6Probe != nullptr)
		net_tcp_close(Ipv6Probe);

	net_tcp_close(Ipv4Owner);
}