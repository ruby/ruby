# frozen_string_literal: true

begin
  require "socket"
  require "test/unit"
  require "io/nonblock"
rescue LoadError
end


class TestSocket_TCPSocket < Test::Unit::TestCase
  def test_inspect
    TCPServer.open("localhost", 0) {|server|
      assert_match(/AF_INET/, server.inspect)
      TCPSocket.open("localhost", server.addr[1]) {|client|
        assert_match(/AF_INET/, client.inspect)
      }
    }
  end

  def test_initialize_failure
    assert_raise(Socket::ResolutionError) do
      t = TCPSocket.open(nil, nil)
    ensure
      t&.close
    end

    # These addresses are chosen from TEST-NET-1, TEST-NET-2, and TEST-NET-3.
    # [RFC 5737]
    # They are chosen because probably they are not used as a host address.
    # Anyway the addresses are used for bind() and should be failed.
    # So no packets should be generated.
    test_ip_addresses = [
      '192.0.2.1', '192.0.2.42', # TEST-NET-1
      '198.51.100.1', '198.51.100.42', # TEST-NET-2
      '203.0.113.1', '203.0.113.42', # TEST-NET-3
    ]
    begin
      list = Socket.ip_address_list
    rescue NotImplementedError
      return
    end
    test_ip_addresses -= list.reject {|ai| !ai.ipv4? }.map {|ai| ai.ip_address }
    if test_ip_addresses.empty?
      return
    end
    client_addr = test_ip_addresses.first
    client_port = 8000

    server_addr = '127.0.0.1'
    server_port = 80

    e = assert_raise_kind_of(SystemCallError) do
      # Since client_addr is not an IP address of this host,
      # bind() in TCPSocket.new should fail as EADDRNOTAVAIL.
      t = TCPSocket.new(server_addr, server_port, client_addr, client_port)
    ensure
      t&.close
    end
    assert_include e.message, "for \"#{client_addr}\" port #{client_port}"
  end

  def test_port_out_of_range
    TCPServer.open("localhost", 0) {|server|
      port = server.addr[1] + 65536
      assert_raise(Socket::ResolutionError) do
        TCPSocket.open("localhost", port).close
      end
      assert_raise(Socket::ResolutionError) do
        TCPSocket.open("localhost", port, fast_fallback: false).close
      end
    }
    assert_raise(Socket::ResolutionError) do
      TCPServer.open("127.0.0.1", 70000).close
    end
  end

  def test_initialize_resolv_timeout
    TCPServer.open("localhost", 0) do |svr|
      th = Thread.new {
        c = svr.accept
        c.close
      }
      addr = svr.addr
      s = TCPSocket.new(addr[3], addr[1], resolv_timeout: 10)
      th.join
    ensure
      s.close()
    end
  end

  def test_tcp_initialize_resolv_timeout
    server = TCPServer.new("127.0.0.1", 0)
    port = server.connect_address.ip_port
    server.close

    # Without IPv6, only IPv4 is resolved and test_mode_settings are not
    # applied, so the connection to the closed port is refused immediately.
    expected = defined?(Socket::AF_INET6) ? IO::TimeoutError : Errno::ECONNREFUSED
    assert_raise(expected) do
      TCPSocket.new(
        "localhost",
        port,
        resolv_timeout: 0.01,
        fast_fallback: true,
        test_mode_settings: { delay: { ipv6: 1000, ipv4: 1000 } }
      )
    end
  end

  def test_tcp_initialize_open_timeout
    server = TCPServer.new("127.0.0.1", 0)
    port = server.connect_address.ip_port
    server.close

    # Without IPv6, only IPv4 is resolved and test_mode_settings are not
    # applied, so the connection to the closed port is refused immediately.
    expected = defined?(Socket::AF_INET6) ? IO::TimeoutError : Errno::ECONNREFUSED
    assert_raise(expected) do
      TCPSocket.new(
        "localhost",
        port,
        open_timeout: 0.01,
        fast_fallback: true,
        test_mode_settings: { delay: { ipv4: 1000 } }
      )
    end
  end

  def test_initialize_open_timeout_with_other_timeouts
    assert_raise(ArgumentError) do
      TCPSocket.new("localhost", 12345, open_timeout: 0.01, resolv_timeout: 0.01)
    end
  end

  def test_initialize_invalid_open_timeout_keeps_stdin_open
    assert_separately %w[-rsocket -W1], <<~RUBY
    assert_raise(ArgumentError) do
      TCPSocket.new("localhost", 12345, open_timeout: -1, fast_fallback: true)
    end
    assert_nothing_raised { STDIN.stat }
    RUBY
  end

  def test_initialize_connect_timeout
    assert_raise(IO::TimeoutError, Errno::ENETUNREACH, Errno::EACCES) do
      TCPSocket.new("192.0.2.1", 80, connect_timeout: 0)
    end
  end

  def test_initialize_connect_timeout_is_not_left_to_the_system
    # Windows used to connect(2) in blocking mode, which returns only after
    # Winsock's own ~21s timeout.  [Bug #19609]
    # Which error an unroutable address produces depends on the network, so
    # assert on the time taken rather than on the exception.
    started_at = Process.clock_gettime(Process::CLOCK_MONOTONIC)
    error = nil
    begin
      TCPSocket.new("192.0.2.1", 80, connect_timeout: 0.5).close
    rescue IO::TimeoutError, SystemCallError => error
    end
    elapsed = Process.clock_gettime(Process::CLOCK_MONOTONIC) - started_at
    assert_operator elapsed, :<, 10, "connect_timeout was ignored"
    assert_operator elapsed, :>=, 0.4 if IO::TimeoutError === error
  end

  def test_initialize_connection_refused
    server = TCPServer.new("127.0.0.1", 0)
    port = server.connect_address.ip_port
    server.close

    assert_raise(Errno::ECONNREFUSED) do
      TCPSocket.new("127.0.0.1", port, connect_timeout: 10)
    end
  end

  def test_recvfrom
    TCPServer.open("localhost", 0) {|svr|
      th = Thread.new {
        c = svr.accept
        c.write "foo"
        c.close
      }
      addr = svr.addr
      TCPSocket.open(addr[3], addr[1]) {|sock|
        assert_equal(["foo", nil], sock.recvfrom(0x10000))
      }
      th.join
    }
  end

  def test_encoding
    TCPServer.open("localhost", 0) {|svr|
      th = Thread.new {
        c = svr.accept
        c.write "foo\r\n"
        c.close
      }
      addr = svr.addr
      TCPSocket.open(addr[3], addr[1]) {|sock|
        assert_equal(true, sock.binmode?)
        s = sock.gets
        assert_equal("foo\r\n", s)
        assert_equal(Encoding.find("ASCII-8BIT"), s.encoding)
      }
      th.join
    }
  end

  def test_accept_nonblock
    TCPServer.open("localhost", 0) {|svr|
      assert_raise(IO::WaitReadable) { svr.accept_nonblock }
      assert_equal :wait_readable, svr.accept_nonblock(exception: false)
      assert_raise(IO::WaitReadable) { svr.accept_nonblock(exception: true) }
    }
  end

  def test_accept_multithread
    attempts_count       = 5
    server_threads_count = 3
    client_threads_count = 3

    attempts_count.times do
      server_threads = Array.new(server_threads_count) do
        Thread.new do
          TCPServer.open("localhost", 0) do |server|
            accept_threads = Array.new(client_threads_count) do
              Thread.new { server.accept.close }
            end
            client_threads = Array.new(client_threads_count) do
              Thread.new { TCPSocket.open(server.addr[3], server.addr[1]) {} }
            end
            client_threads.each(&:join)
            accept_threads.each(&:join)
          end
        end
      end

      server_threads.each(&:join)
    end
  end

  def test_initialize_v6_hostname_resolved_earlier
    omit_unless_ipv6

    begin
      # Verify that "localhost" can be resolved to an IPv6 address
      Socket.getaddrinfo("localhost", 0, Socket::AF_INET6)
      server = TCPServer.new("::1", 0)
    rescue Socket::ResolutionError, Errno::EADDRNOTAVAIL # IPv6 is not supported
      return
    end

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    port = server.addr[1]

    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv4: 1000 } }
    )
    assert_true(socket.remote_address.ipv6?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_v4_hostname_resolved_earlier
    server = TCPServer.new("127.0.0.1", 0)
    port = server.addr[1]

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv6: 1000 } }
    )
    assert_true(socket.remote_address.ipv4?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_fast_fallback_returns_nonblocking_socket
    omit "IO#nonblock? is not available on Windows" if RUBY_PLATFORM =~ /mswin|mingw/

    server = TCPServer.new("127.0.0.1", 0)
    port = server.addr[1]

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv6: 1000 } }
    )
    assert_predicate(socket, :nonblock?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_v6_hostname_resolved_in_resolution_delay
    omit_unless_ipv6

    begin
      # Verify that "localhost" can be resolved to an IPv6 address
      Socket.getaddrinfo("localhost", 0, Socket::AF_INET6)
      server = TCPServer.new("::1", 0)
    rescue Socket::ResolutionError, Errno::EADDRNOTAVAIL # IPv6 is not supported
      return
    end

    port = server.addr[1]
    delay_time = 25 # Socket::RESOLUTION_DELAY (private) is 50ms

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv6: delay_time } }
    )
    # Another process may be listening on the same port on 127.0.0.1.
    omit "connected to an unrelated process on the same port" unless socket.remote_address.ipv6?
    server_thread.join(3)
    assert_not_nil(accepted, "server did not accept the connection")
    assert_equal(socket.local_address.to_sockaddr, accepted.remote_address.to_sockaddr)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_v6_hostname_resolved_earlier_and_v6_server_is_not_listening
    ipv4_address = "127.0.0.1"
    server = Socket.new(Socket::AF_INET, :STREAM)
    server.bind(Socket.pack_sockaddr_in(0, ipv4_address))
    port = server.connect_address.ip_port

    accepted = nil
    server_thread = Thread.new { server.listen(1); accepted, _ = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv4: 10 } }
    )
    # Another process may be listening on the same port on ::1.
    omit "connected to an unrelated process on the same port" if socket.remote_address.ipv6?
    server_thread.join(3)
    assert_not_nil(accepted, "server did not accept the connection")
    assert_equal(socket.local_address.to_sockaddr, accepted.remote_address.to_sockaddr)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_v6_hostname_resolved_later_and_v6_server_is_not_listening
    server = Socket.new(Socket::AF_INET, :STREAM)
    server.bind(Socket.pack_sockaddr_in(0, "127.0.0.1"))
    port = server.connect_address.ip_port

    accepted = nil
    server_thread = Thread.new { server.listen(1); accepted, _ = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv6: 25 } }
    )
    # Another process may be listening on the same port on ::1.
    omit "connected to an unrelated process on the same port" if socket.remote_address.ipv6?
    server_thread.join(3)
    assert_not_nil(accepted, "server did not accept the connection")
    assert_equal(socket.local_address.to_sockaddr, accepted.remote_address.to_sockaddr)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_v6_hostname_resolution_failed_and_v4_hostname_resolution_is_success
    server = TCPServer.new("127.0.0.1", 0)
    port = server.addr[1]

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: { ipv4: 10 }, error: { ipv6: Socket::EAI_FAIL } }
    )
    assert_true(socket.remote_address.ipv4?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_ignores_malformed_test_mode_settings
    return if RUBY_PLATFORM =~ /mswin|mingw|cygwin/

    server = TCPServer.new("127.0.0.1", 0)
    port = server.addr[1]

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    socket = TCPSocket.new(
      "localhost",
      port,
      fast_fallback: true,
      test_mode_settings: { delay: 1, error: 1 }
    )
    assert_equal(port, socket.remote_address.ip_port)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_resolv_timeout_with_connection_failure
    omit_unless_ipv6
    if RUBY_PLATFORM =~ /mswin|mingw|cygwin/
      omit "Windows reports a refused loopback connection two seconds after " \
           "connect(2), so the IPv6 attempt is still in flight when " \
           "resolv_timeout expires"
    end

    begin
      server = TCPServer.new("::1", 0)
    rescue Errno::EADDRNOTAVAIL # IPv6 is not supported
      return
    end

    port = server.connect_address.ip_port
    server.close

    assert_raise(IO::TimeoutError) do
      TCPSocket.new(
        "localhost",
        port,
        resolv_timeout: 0.01,
        fast_fallback: true,
        test_mode_settings: { delay: { ipv4: 1000 } }
      )
    end
  end

  def test_initialize_with_hostname_resolution_failure_after_connection_failure
    omit_unless_ipv6

    begin
      server = TCPServer.new("::1", 0)
    rescue Errno::EADDRNOTAVAIL # IPv6 is not supported
      return
    end

    port = server.connect_address.ip_port
    server.close

    assert_raise(Errno::ECONNREFUSED) do
      TCPSocket.new(
        "localhost",
        port,
        fast_fallback: true,
        test_mode_settings: { delay: { ipv4: 100 }, error: { ipv4: Socket::EAI_FAIL } }
      )
    end
  end

  def test_initialize_with_connection_failure_after_hostname_resolution_failure
    server = TCPServer.new("127.0.0.1", 0)
    port = server.connect_address.ip_port
    server.close

    assert_raise(Errno::ECONNREFUSED) do
      TCPSocket.new(
        "localhost",
        port,
        fast_fallback: true,
        test_mode_settings: { delay: { ipv4: 100 }, error: { ipv6: Socket::EAI_FAIL } }
      )
    end
  end

  def test_initialize_v4_hostname_resolution_failure_after_v6_address_family_error
    omit_unless_ipv6 "test_mode_settings only take effect when resolving both IPv6 and IPv4"
    return if RUBY_PLATFORM =~ /mswin|mingw|cygwin/
    omit "EAI_ADDRFAMILY is not defined" unless defined?(Socket::EAI_ADDRFAMILY)

    e = assert_raise(Socket::ResolutionError) do
      TCPSocket.new(
        "localhost",
        12345,
        fast_fallback: true,
        test_mode_settings: { delay: { ipv4: 100 }, error: { ipv6: Socket::EAI_ADDRFAMILY, ipv4: Socket::EAI_FAIL } }
      )
    end
    assert_equal(Socket::EAI_FAIL, e.error_code)
  end

  def test_initialize_v6_connected_socket_with_v6_address
    omit_unless_ipv6
    begin
      server = TCPServer.new("::1", 0)
    rescue Errno::EADDRNOTAVAIL # IPv6 is not supported
      return
    end

    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    port = server.addr[1]

    socket = TCPSocket.new("::1", port)
    assert_true(socket.remote_address.ipv6?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_v4_connected_socket_with_v4_address
    server = TCPServer.new("127.0.0.1", 0)
    accepted = nil
    server_thread = Thread.new { accepted = server.accept }
    port = server.addr[1]

    socket = TCPSocket.new("127.0.0.1", port)
    assert_true(socket.remote_address.ipv4?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_initialize_fast_fallback_is_false
    server = TCPServer.new("127.0.0.1", 0)
    _, port, = server.addr
    accepted = nil
    server_thread = Thread.new { accepted = server.accept }

    socket = TCPSocket.new("127.0.0.1", port, fast_fallback: false)
    assert_true(socket.remote_address.ipv4?)
  ensure
    stop_accept_thread(server_thread, socket)
    accepted&.close
    server&.close
    socket&.close
  end

  def test_accept_interrupted_by_close
    assert_interrupted_accept_closes_socket {|server, _| server.close }
  end

  def test_accept_interrupted_by_kill
    assert_interrupted_accept_closes_socket {|_, accept_thread| accept_thread.kill }
  end

  private

  def omit_unless_ipv6(reason = "IPv6 is not supported")
    omit reason unless defined?(Socket::AF_INET6)
  end

  def assert_interrupted_accept_closes_socket
    30.times do
      server = TCPServer.new("127.0.0.1", 0)
      port = server.addr[1]
      accepted = Thread::Queue.new
      accept_thread = Thread.new do
        first = true
        Thread.handle_interrupt(Object => :on_blocking) do
          loop do
            server.accept.close
            if first
              accepted.push(true)
              first = false
            end
          end
        end
      rescue IOError
      end
      # Linux can drop a connection with no reset when the handshake
      # finishes while the listener closes. The client writes a byte
      # so a dropped connection gets a reset.
      client_threads = Array.new(4) do
        Thread.new do
          nil while TCPSocket.open("127.0.0.1", port, connect_timeout: 1) {|s| s.write("x"); s.wait_readable(10) }
        rescue Errno::ECONNREFUSED, Errno::ECONNRESET, Errno::ECONNABORTED, Errno::EPIPE, Errno::EPROTOTYPE, Errno::ENOBUFS, IO::TimeoutError
          true
        end
      end
      assert(accepted.pop(timeout: 10), "accept thread did not accept a connection")
      sleep(rand * 0.005)
      yield server, accept_thread
      accept_thread.join
      server.close
      assert_equal([true] * 4, client_threads.map(&:value), "[Bug #22286]")
    ensure
      server&.close
      accept_thread&.kill&.join
      client_threads&.each {|t| t.kill.join }
    end
  end

  # On success, wait for the accept thread to finish. If the test failed
  # before the client connected, `server.accept` never returns, so kill
  # the thread instead of waiting for it.
  def stop_accept_thread(server_thread, socket)
    return unless server_thread
    server_thread.join(1) if socket
    server_thread.kill.join
  end
end if defined?(TCPSocket)
