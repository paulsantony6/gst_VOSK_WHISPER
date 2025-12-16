#include "JsonEventServer.h"
#include <iostream>
#include <sstream>
#include <poll.h>
#include <fcntl.h>
#include <fstream>

#include <nlohmann/json.hpp>

using ordered_json = nlohmann::ordered_json;

JsonEventServer::JsonEventServer(int port)
	: _port(port)
{
}

JsonEventServer::~JsonEventServer()
{
	stop();
}

bool JsonEventServer::start()
{
	_listen_fd = socket(AF_INET, SOCK_STREAM, 0);
	if (_listen_fd == INVALID_SOCKET) {
		perror("socket");
		return false;
	}

	int yes = 1;
	setsockopt(_listen_fd, SOL_SOCKET, SO_REUSEADDR,
		   reinterpret_cast<char *>(&yes), sizeof(yes));

	sockaddr_in addr{};
	addr.sin_family = AF_INET;
	addr.sin_port = htons(_port);
	addr.sin_addr.s_addr = INADDR_ANY;

	if (bind(_listen_fd, reinterpret_cast<sockaddr *>(&addr),
		 sizeof(addr)) == SOCKET_ERROR) {
		perror("bind");
		closesocket(_listen_fd);
		return false;
	}

	if (listen(_listen_fd, 5) == SOCKET_ERROR) {
		perror("listen");
		closesocket(_listen_fd);
		return false;
	}

	_running = true;
	_listener_thread = std::thread(&JsonEventServer::listener_loop, this);
	std::cout << "Listening for JSON clients on port " << _port << "\n";
	return true;
}

void JsonEventServer::stop()
{
	if (!_running.exchange(false)) {
		// Already stopped or stopping, nothing to do.
		return;
	}
	std::cout << "Stopping the server.\n";

	// 1) Shutdown the listen FD to unblock the poll()/accept() in the listener thread
	if (_listen_fd != INVALID_SOCKET) {
		::shutdown(_listen_fd, SHUT_RDWR);
	}

	// 2) Wait for the listener thread to complete its final loop and exit.
	if (_listener_thread.joinable()) {
		_listener_thread.join();
		std::cout << "Listener thread joined.\n";
	}

	// 3) Now that the listener thread is gone, no new clients can be accepted.
	//    We can safely close the listening socket completely.
	if (_listen_fd != INVALID_SOCKET) {
		closesocket(_listen_fd);
		_listen_fd = INVALID_SOCKET;
		std::cout << "Listener socket closed.\n";
	}

	// 4) Close all client sockets. Broadcasting threads will no longer
	//    do work because _running is false.
	{
		std::lock_guard<std::mutex> lock(_clients_mtx);
		for (SOCKET fd : _client_fds) {
			::shutdown(fd, SHUT_RDWR);
			closesocket(fd);
		}
		_client_fds.clear();
		std::cout << "Closed all client sockets.\n";
	}
}

void JsonEventServer::broadcast_event(bool flag)
{
	if (!_running) {
		return;
	}

	// Load hostname only once
	if (_hostname.empty()) {
		std::ifstream hostname_file("/etc/hostname");
		if (hostname_file.is_open()) {
			std::getline(hostname_file, _hostname);
			hostname_file.close();
			// Remove trailing whitespace or newline
			_hostname.erase(std::remove_if(_hostname.begin(),
						       _hostname.end(),
						       ::isspace),
					_hostname.end());
		} else {
			_hostname = "unknown_device";
		}
	}

	// Build JSON
	ordered_json j;
	j["status"] = "EVENT";
	j["device_id"] = _hostname;
	j["event_type"] = "word_gate";
	j["event"] = flag ? "start" : "end";

	std::string msg = j.dump() + "\n";
	printf("Broadcasting event: %s", msg.c_str());

	// Broadcast to all clients
	std::lock_guard<std::mutex> lock(_clients_mtx);
	auto fds_copy = _client_fds; // Iterate on a copy
	for (SOCKET fd : fds_copy) {
		int sent =
			send(fd, msg.c_str(), static_cast<int>(msg.size()), 0);
		if (sent == SOCKET_ERROR) {
			closesocket(fd);
			_client_fds.erase(fd); // Erase from the main set
		}
	}
}

void JsonEventServer::broadcast_volume(const volumeData_t &vol)
{
	// CRITICAL FIX: Do not attempt to send if the server is not running.
	if (!_running) {
		return;
	}

	/* Example JSON:
    {"left_curr_db":-100,"right_curr_db":-100,"left_curr":0,"right_curr":0}
    */
	ordered_json j;
	j["left_curr_db"] = vol.LeftCurrDb;
	j["right_curr_db"] = vol.RightCurrDb;
	j["left_curr"] = vol.LeftCurr;
	j["right_curr"] = vol.RightCurr;

	std::string msg = j.dump() + "\n";
	// printf("Sending info: %s", msg.c_str());
	const int send_flags = MSG_NOSIGNAL;

	std::lock_guard<std::mutex> lock(_clients_mtx);
	// Use a range-based for loop for cleaner iteration and to avoid iterator invalidation issues.
	// We create a copy of the FDs to iterate over, so we can safely modify the original set.
	auto fds_copy = _client_fds;
	for (SOCKET fd : fds_copy) {
		int sent = send(fd, msg.c_str(), static_cast<int>(msg.size()),
				send_flags);
		if (sent == SOCKET_ERROR) {
			// The client disconnected, clean up.
			closesocket(fd);
			_client_fds.erase(fd); // Erase from the main set
		}
	}
}

void JsonEventServer::listener_loop()
{
	const size_t MAX_CLIENTS = 30; // Set your desired client limit here

	// Make the listening socket non-blocking
	int flags = fcntl(_listen_fd, F_GETFL, 0);
	if (flags != -1) {
		fcntl(_listen_fd, F_SETFL, flags | O_NONBLOCK);
	}

	struct pollfd pfd;
	pfd.fd = _listen_fd;
	pfd.events = POLLIN;

	while (_running) {
		int ret = poll(&pfd, 1, 500); // 500 ms timeout

		if (ret < 0) {
			if (errno == EINTR)
				continue; // interrupted, retry
			perror("poll");
			break;
		} else if (ret == 0) {
			continue; // timeout, check _running again
		}

		if (pfd.revents & POLLIN) {
			sockaddr_in client_addr;
			socklen_t len = sizeof(client_addr);
			SOCKET client_fd = accept(
				_listen_fd,
				reinterpret_cast<sockaddr *>(&client_addr),
				&len);
			if (client_fd == INVALID_SOCKET) {
				if (!_running)
					break;
				perror("accept");
				continue;
			}

			{
				std::lock_guard<std::mutex> lock(_clients_mtx);
				if (_client_fds.size() >= MAX_CLIENTS) {
					std::cerr
						<< "Max clients reached. Refusing connection.\n";
					closesocket(client_fd);
					continue;
				}

				_client_fds.insert(client_fd);
			}

			char ip[INET_ADDRSTRLEN];
			inet_ntop(AF_INET, &client_addr.sin_addr, ip,
				  sizeof(ip));
			std::cout << "Client connected: " << ip << ":"
				  << ntohs(client_addr.sin_port) << "\n";
		}
	}

	std::cout << "Closed the listener\n";
}
