# frozen_string_literal: true
=begin
= Info
  'OpenSSL for Ruby 2' project
  Copyright (C) 2001 GOTOU YUUZOU <gotoyuzo@notwork.org>
  All rights reserved.

= Licence
  This program is licensed under the same licence as Ruby.
  (See the file 'COPYING'.)
=end

require "openssl/buffering"

if defined?(OpenSSL::SSL)

require "io/wait" if RUBY_VERSION < "3.2"
require "ipaddr"
require "socket"

module OpenSSL
  module SSL
    class SSLContext
      DEFAULT_PARAMS = { # :nodoc:
        :verify_mode => OpenSSL::SSL::VERIFY_PEER,
        :verify_hostname => true,
        :options => -> {
          opts = OpenSSL::SSL::OP_ALL
          opts &= ~OpenSSL::SSL::OP_DONT_INSERT_EMPTY_FRAGMENTS
          opts |= OpenSSL::SSL::OP_NO_COMPRESSION
          opts
        }.call
      }

      if !OpenSSL::OPENSSL_VERSION.start_with?("OpenSSL")
        DEFAULT_PARAMS.merge!(
          min_version: OpenSSL::SSL::TLS1_VERSION,
          ciphers: %w{
            ECDHE-ECDSA-AES128-GCM-SHA256
            ECDHE-RSA-AES128-GCM-SHA256
            ECDHE-ECDSA-AES256-GCM-SHA384
            ECDHE-RSA-AES256-GCM-SHA384
            DHE-RSA-AES128-GCM-SHA256
            DHE-DSS-AES128-GCM-SHA256
            DHE-RSA-AES256-GCM-SHA384
            DHE-DSS-AES256-GCM-SHA384
            ECDHE-ECDSA-AES128-SHA256
            ECDHE-RSA-AES128-SHA256
            ECDHE-ECDSA-AES128-SHA
            ECDHE-RSA-AES128-SHA
            ECDHE-ECDSA-AES256-SHA384
            ECDHE-RSA-AES256-SHA384
            ECDHE-ECDSA-AES256-SHA
            ECDHE-RSA-AES256-SHA
            DHE-RSA-AES128-SHA256
            DHE-RSA-AES256-SHA256
            DHE-RSA-AES128-SHA
            DHE-RSA-AES256-SHA
            DHE-DSS-AES128-SHA256
            DHE-DSS-AES256-SHA256
            DHE-DSS-AES128-SHA
            DHE-DSS-AES256-SHA
            AES128-GCM-SHA256
            AES256-GCM-SHA384
            AES128-SHA256
            AES256-SHA256
            AES128-SHA
            AES256-SHA
          }.join(":").freeze,
        )
      end
      DEFAULT_PARAMS.freeze

      DEFAULT_CERT_STORE = OpenSSL::X509::Store.new # :nodoc:
      DEFAULT_CERT_STORE.set_default_paths

      # A callback invoked during the server-side handshake when the client
      # sends the Server Name Indication (SNI) extension.
      #
      # The callback is invoked with an SSLSocket and the server name requested
      # by the client as a String.
      #
      # A typical use case is to select the appropriate server certificate.
      # The callback can use SSLSocket#add_certificate to add certificates and
      # their corresponding private keys. It should return +nil+ to continue
      # the handshake and notify the client that the server name is accepted.
      #
      # Alternatively, the callback can return an SSLContext to switch the
      # context used for the connection. However, doing so is discouraged
      # because the underlying \OpenSSL API SSL_set_SSL_CTX() has complex and
      # inconsistent semantics.
      #
      # See also the man page SSL_CTX_set_tlsext_servername_callback(3).
      #
      # === Example
      #   ctx = OpenSSL::SSL::SSLContext.new
      #   ctx.servername_cb = proc do |ssl_socket, server_name|
      #     if server_name == "example.com"
      #       cert = OpenSSL::X509::Certificate.new(File.read("cert.pem"))
      #       privkey = OpenSSL::PKey.read(File.read("cert_privkey.pem"))
      #       ssl_socket.add_certificate(cert, privkey)
      #     else
      #       # Aborts the handshake with an "unrecognized_name" alert.
      #       raise "unknown SNI hostname: #{server_name}"
      #     end
      #     nil
      #   end
      attr_accessor :servername_cb

      # call-seq:
      #    SSLContext.new           -> ctx
      #    SSLContext.new(:TLSv1)   -> ctx
      #    SSLContext.new("SSLv23") -> ctx
      #
      # Creates a new SSL context.
      #
      # If an argument is given, #ssl_version= is called with the value. Note
      # that this form is deprecated. New applications should use #min_version=
      # and #max_version= as necessary.
      #
      # For DTLS contexts, use SSLContext.dtls instead.
      def initialize(version = nil)
        self.ssl_version = version if version
        self.verify_mode = OpenSSL::SSL::VERIFY_NONE
        self.verify_hostname = false
      end

      ##
      # call-seq:
      #   ctx.set_params(params = {}) -> params
      #
      # Sets saner defaults optimized for the use with HTTP-like protocols.
      #
      # If a Hash _params_ is given, the parameters are overridden with it.
      # The keys in _params_ must be assignment methods on SSLContext.
      #
      # If the verify_mode is not VERIFY_NONE and ca_file, ca_path and
      # cert_store are not set then the system default certificate store is
      # used.
      def set_params(params={})
        params = DEFAULT_PARAMS.merge(params)
        self.options |= params.delete(:options) # set before min_version/max_version
        params.each{|name, value| self.__send__("#{name}=", value) }
        if self.verify_mode != OpenSSL::SSL::VERIFY_NONE
          unless self.ca_file or self.ca_path or self.cert_store
            if not defined?(Ractor) or Ractor.current == Ractor.main
              self.cert_store = DEFAULT_CERT_STORE
            else
              self.cert_store = Ractor.current[:__openssl_default_store__] ||=
                OpenSSL::X509::Store.new.tap { |store|
                  store.set_default_paths
                }
            end
          end
        end
        return params
      end

      # call-seq:
      #    ctx.ssl_version = :TLSv1
      #    ctx.ssl_version = "SSLv23"
      #
      # Sets the SSL/TLS protocol version for the context. This forces
      # connections to use only the specified protocol version. This is
      # deprecated and only provided for backwards compatibility. Use
      # #min_version= and #max_version= instead.
      #
      # === History
      # As the name hints, this used to call the SSL_CTX_set_ssl_version()
      # function which sets the SSL method used for connections created from
      # the context. As of Ruby/OpenSSL 2.1, this accessor method is
      # implemented to call #min_version= and #max_version= instead.
      def ssl_version=(meth)
        meth = meth.to_s if meth.is_a?(Symbol)
        if /(?<type>_client|_server)\z/ =~ meth
          meth = $`
          if $VERBOSE
            warn "#{caller(1, 1)[0]}: method type #{type.inspect} is ignored"
          end
        end
        version = METHODS_MAP[meth.intern] or
          raise ArgumentError, "unknown SSL method `%s'" % meth
        self.min_version = self.max_version = version
      end

      METHODS_MAP = {
        SSLv23: 0,
        SSLv2: OpenSSL::SSL::SSL2_VERSION,
        SSLv3: OpenSSL::SSL::SSL3_VERSION,
        TLSv1: OpenSSL::SSL::TLS1_VERSION,
        TLSv1_1: OpenSSL::SSL::TLS1_1_VERSION,
        TLSv1_2: OpenSSL::SSL::TLS1_2_VERSION,
      }.freeze
      private_constant :METHODS_MAP

      # The list of available SSL/TLS methods. This constant is only provided
      # for backwards compatibility.
      METHODS = METHODS_MAP.flat_map { |name,|
        [name, :"#{name}_client", :"#{name}_server"]
      }.freeze
      deprecate_constant :METHODS
    end

    module SocketForwarder
      # The file descriptor for the socket.
      def fileno
        to_io.fileno
      end

      def addr
        to_io.addr
      end

      def peeraddr
        to_io.peeraddr
      end

      def local_address
        to_io.local_address
      end

      def remote_address
        to_io.remote_address
      end

      def setsockopt(level, optname, optval)
        to_io.setsockopt(level, optname, optval)
      end

      def getsockopt(level, optname)
        to_io.getsockopt(level, optname)
      end

      def fcntl(*args)
        to_io.fcntl(*args)
      end

      def closed?
        to_io.closed?
      end

      def do_not_reverse_lookup=(flag)
        to_io.do_not_reverse_lookup = flag
      end

      def close_on_exec=(value)
        to_io.close_on_exec = value
      end

      def close_on_exec?
        to_io.close_on_exec?
      end

      # Calls IO#wait on the underlying socket.
      #
      # Note that this method may block even when there is data immediately
      # available to read, unlike IO#wait_readable.
      def wait(*args)
        to_io.wait(*args)
      end

      # Calls IO#wait_readable on the underlying socket.
      #
      # Note that this method may block even when there is data immediately
      # available to read, unlike IO#wait_readable.
      def wait_readable(*args)
        to_io.wait_readable(*args)
      end

      # Calls IO#wait_writable on the underlying socket.
      def wait_writable(*args)
        to_io.wait_writable(*args)
      end
    end

    def verify_certificate_identity(cert, hostname)
      should_verify_common_name = true
      cert.extensions.each{|ext|
        next if ext.oid != "subjectAltName"
        sequence = OpenSSL::ASN1.decode(ext.value_der)
        unless sequence.is_a?(OpenSSL::ASN1::Sequence) &&
            sequence.value.is_a?(Array)
          return false
        end
        sequence.value.each{|san|
          return false unless san.tag_class == :CONTEXT_SPECIFIC
          case san.tag
          when 2 # dNSName in GeneralName (RFC5280)
            return false unless san.value.is_a?(String)
            should_verify_common_name = false
            return true if verify_hostname(hostname, san.value)
          when 7 # iPAddress in GeneralName (RFC5280)
            return false unless san.value.is_a?(String)
            should_verify_common_name = false
            if san.value.size == 4 || san.value.size == 16
              begin
                return true if san.value == IPAddr.new(hostname).hton
              rescue IPAddr::InvalidAddressError
              end
            end
          end
        }
      }
      if should_verify_common_name
        cert.subject.to_a.each{|oid, value|
          if oid == "CN"
            return true if verify_hostname(hostname, value)
          end
        }
      end
      return false
    rescue OpenSSL::OpenSSLError
      # Malformed DER encoding, or extensions or subject contain an OID that
      # is too long for OpenSSL to process
      return false
    end
    module_function :verify_certificate_identity

    def verify_hostname(hostname, san) # :nodoc:
      # RFC 5280, IA5String is limited to the set of ASCII characters
      return false unless san.ascii_only?
      return false unless hostname.ascii_only?

      # See RFC 6125, section 6.4.1
      # Matching is case-insensitive.
      san_parts = san.downcase.split(".", -1)
      return false if san_parts.empty? || san_parts.any?(&:empty?)

      # Matching is case-insensitive.
      host_parts = hostname.downcase.delete_suffix(".").split(".", -1)

      # TODO: this behavior should probably be more strict
      return san_parts == host_parts if san_parts.size < 2

      # RFC 6125, section 6.4.3, subitem 2.
      # If the wildcard character is the only character of the left-most
      # label in the presented identifier, the client SHOULD NOT compare
      # against anything but the left-most label of the reference
      # identifier (e.g., *.example.com would match foo.example.com but
      # not bar.foo.example.com or example.com).
      return false unless san_parts.size == host_parts.size

      # RFC 6125, section 6.4.3, subitem 1.
      # The client SHOULD NOT attempt to match a presented identifier in
      # which the wildcard character comprises a label other than the
      # left-most label (e.g., do not match bar.*.example.net).
      return false unless verify_wildcard(host_parts.shift, san_parts.shift)

      san_parts.join(".") == host_parts.join(".")
    end
    module_function :verify_hostname

    def verify_wildcard(domain_component, san_component) # :nodoc:
      parts = san_component.split("*", -1)

      return false if parts.size > 2
      return san_component == domain_component if parts.size <= 1

      # RFC 6125, section 6.4.3, subitem 3.
      # The client SHOULD NOT attempt to match a presented identifier
      # where the wildcard character is embedded within an A-label or
      # U-label of an internationalized domain name.
      return false if domain_component.start_with?("xn--") && san_component != "*"

      parts[0].length + parts[1].length < domain_component.length &&
      domain_component.start_with?(parts[0]) &&
      domain_component.end_with?(parts[1])
    end
    module_function :verify_wildcard

    class SSLSocket
      include Buffering
      include SocketForwarder

      attr_reader :hostname

      # The SSLContext object used in this connection.
      attr_reader :context

      # Whether to close the underlying socket as well, when the SSL/TLS
      # connection is shut down. This defaults to +false+.
      attr_accessor :sync_close

      # call-seq:
      #    ssl.sysclose => nil
      #
      # Tries to send "close notify" to the peer and shut down the SSL/TLS
      # connection gracefully.
      #
      # If the underlying socket is not writable, the alert may not be sent,
      # because #sysclose cannot block. See #ssl_shutdown if you need strict
      # guarantees.
      #
      # If sync_close is set to +true+, the underlying IO is also closed.
      def sysclose
        return if closed?
        ssl_shutdown
        nil
      rescue SystemCallError, OpenSSL::SSL::SSLError
      ensure
        io.close if sync_close
      end

      # Ruby 3.2
      IO_TimeoutError = defined?(IO::TimeoutError) ? IO::TimeoutError : IOError
      private_constant :IO_TimeoutError

      def timeout
        io = self.io
        unless io.respond_to?(:timeout)
          return nil
        end
        io.timeout
      end

      def timeout=(value)
        io = self.io
        unless io.respond_to?(:timeout=)
          raise NotImplementedError,
            "IO#timeout= is not available on this Ruby version"
        end
        io.timeout = value
      end

      private def blocking(timeout = self.timeout)
        if timeout
          remaining = timeout
          start = Process.clock_gettime(Process::CLOCK_MONOTONIC)
        end

        while true
          ret = yield
          if :wait_readable == ret
            io.wait_readable(remaining) or raise IO_TimeoutError,
              "Timed out while waiting to become readable!"
          elsif :wait_writable == ret
            io.wait_writable(remaining) or raise IO_TimeoutError,
              "Timed out while waiting to become writable!"
          else
            return ret
          end

          if timeout
            now = Process.clock_gettime(Process::CLOCK_MONOTONIC)
            remaining = [0, timeout - (now - start)].max
          end
        end
      end

      private def check_nonblock(ret)
        if :wait_readable == ret
          raise SSLErrorWaitReadable, "read would block"
        elsif :wait_writable == ret
          raise SSLErrorWaitWritable, "write would block"
        else
          ret
        end
      end

      # :call-seq:
      #    ssl.connect(timeout: ssl.timeout) -> self
      #
      # Initiates an SSL/TLS handshake with a server.
      #
      # If _timeout_ is specified, and if the handshake does not complete
      # within _timeout_ seconds, IO::TimeoutError is raised.
      def connect(timeout: self.timeout)
        blocking(timeout) { ssl_connect }
      end

      # :call-seq:
      #    ssl.connect_nonblock -> self
      #    ssl.connect_nonblock(exception: false) -> self, :wait_readable, or :wait_writable
      #
      # Initiates the SSL/TLS handshake as a client in non-blocking manner.
      #
      #   # emulates blocking connect
      #   begin
      #     ssl.connect_nonblock
      #   rescue IO::WaitReadable
      #     ssl.wait_readable
      #     retry
      #   rescue IO::WaitWritable
      #     ssl.wait_writable
      #     retry
      #   end
      #
      # By specifying a keyword argument _exception_ to +false+, you can
      # indicate that connect_nonblock should not raise an IO::WaitReadable or
      # IO::WaitWritable exception, but return the symbol +:wait_readable+ or
      # +:wait_writable+ instead.
      def connect_nonblock(exception: true)
        ret = ssl_connect
        check_nonblock(ret) if exception
        ret
      end

      # :call-seq:
      #    ssl.accept(timeout: ssl.timeout) -> self
      #
      # Waits for a SSL/TLS client to initiate a handshake.
      #
      # If _timeout_ is specified, and if the handshake does not complete
      # within _timeout_ seconds, IO::TimeoutError is raised.
      def accept(timeout: self.timeout)
        blocking(timeout) { ssl_accept }
      end

      # :call-seq:
      #    ssl.accept_nonblock -> self
      #    ssl.accept_nonblock(exception: false) -> self, :wait_readable, or :wait_writable
      #
      # Initiates the SSL/TLS handshake as a server in non-blocking manner.
      #
      #   # emulates blocking accept
      #   begin
      #     ssl.accept_nonblock
      #   rescue IO::WaitReadable
      #     ssl.wait_readable
      #     retry
      #   rescue IO::WaitWritable
      #     ssl.wait_writable
      #     retry
      #   end
      #
      # By specifying a keyword argument _exception_ to +false+, you can
      # indicate that accept_nonblock should not raise an IO::WaitReadable or
      # IO::WaitWritable exception, but return the symbol +:wait_readable+ or
      # +:wait_writable+ instead.
      def accept_nonblock(exception: true)
        ret = ssl_accept
        check_nonblock(ret) if exception
        ret
      end

      # :call-seq:
      #    ssl.sysread(length) -> string
      #    ssl.sysread(length, buffer) -> buffer
      #
      # Reads _length_ bytes from the SSL connection.  If a pre-allocated
      # _buffer_ is provided the data will be written into it.
      def sysread(length, buffer = nil)
        buffer ||= string_new_capacity(length)
        blocking {
          ssl_read(length, buffer) or raise EOFError, "end of file reached"
        }
      end

      # :call-seq:
      #    ssl.sysread_nonblock(length) -> string
      #    ssl.sysread_nonblock(length, buffer) -> buffer
      #    ssl.sysread_nonblock(length, buffer, exception: false) -> buffer, nil, :wait_readable, or :wait_writable
      #
      # A non-blocking version of #sysread.
      private def sysread_nonblock(length, buffer = nil, exception: true)
        buffer ||= string_new_capacity(length)
        ret = ssl_read(length, buffer)
        if exception
          raise EOFError, "end of file reached" if ret.nil?
          check_nonblock(ret)
        end
        ret
      end

      # :call-seq:
      #    ssl.syswrite(string) -> Integer
      #
      # Writes _string_ to the SSL connection.
      def syswrite(string)
        blocking { ssl_write(string) }
      end

      # :call-seq:
      #    ssl.syswrite_nonblock(string) -> Integer
      #    ssl.syswrite_nonblock(string, exception: false) -> Integer, :wait_readable, or :wait_writable
      #
      # Writes _string_ to the SSL connection in a non-blocking manner.
      private def syswrite_nonblock(string, exception: true)
        ret = ssl_write(string)
        check_nonblock(ret) if exception
        ret
      end

      # call-seq:
      #   ssl.post_connection_check(hostname) -> true
      #
      # Perform hostname verification following RFC 6125.
      #
      # This method MUST be called after calling #connect to ensure that the
      # hostname of a remote peer has been verified.
      def post_connection_check(hostname)
        if peer_cert.nil?
          msg = "Peer verification enabled, but no certificate received."
          if using_anon_cipher?
            msg += " Anonymous cipher suite #{cipher[0]} was negotiated. " \
                   "Anonymous suites must be disabled to use peer verification."
          end
          raise SSLError, msg
        end

        unless OpenSSL::SSL.verify_certificate_identity(peer_cert, hostname)
          raise SSLError, "hostname \"#{hostname}\" does not match the server certificate"
        end
        return true
      end

      # call-seq:
      #   ssl.session -> aSession
      #
      # Returns the SSLSession object currently used, or nil if the session is
      # not established.
      def session
        SSL::Session.new(self)
      rescue SSL::Session::SessionError
        nil
      end

      # Close the stream for reading.
      # This method is ignored by OpenSSL as there is no reasonable way to
      # implement it, but exists for compatibility with IO.
      def close_read
        # Unsupported and ignored.
        # Just don't read any more.
      end

      # Closes the stream for writing. The behavior of this method depends on
      # the version of OpenSSL and the TLS protocol in use.
      #
      # - Sends a 'close_notify' alert to the peer.
      # - Does not wait for the peer's 'close_notify' alert in response.
      #
      # In TLS 1.2 and earlier:
      # - On receipt of a 'close_notify' alert, responds with a 'close_notify'
      #   alert of its own and close down the connection immediately,
      #   discarding any pending writes.
      #
      # Therefore, on TLS 1.2, this method will cause the connection to be
      # completely shut down. On TLS 1.3, the connection will remain open for
      # reading only.
      #
      # If the underlying socket is not writable, the alert may not be sent,
      # because #close_write cannot block. See #ssl_shutdown if you need strict
      # guarantees.
      def close_write
        ssl_shutdown
        nil
      rescue SystemCallError, OpenSSL::SSL::SSLError
      end

      # This has always been a private method, but we keep it for one release
      # cycle because removing it appears to break some gems.
      #
      # Please instead use #close_write or #ssl_shutdown.
      private def stop
        warn "OpenSSL::SSL::SSLSocket#stop is deprecated; use " \
          "#close_write or #ssl_shutdown instead"
        close_write
      end

      private

      def using_anon_cipher?
        ctx = OpenSSL::SSL::SSLContext.new
        ctx.ciphers = "aNULL"
        ctx.ciphers.include?(cipher)
      end

      class << self

        # call-seq:
        #   open(remote_host, remote_port, local_host=nil, local_port=nil, context: nil)
        #
        # Creates a new instance of SSLSocket.
        # _remote\_host_ and _remote\_port_ are used to open TCPSocket.
        # If _local\_host_ and _local\_port_ are specified,
        # then those parameters are used on the local end to establish the connection.
        # If _context_ is provided,
        # the SSL Sockets initial params will be taken from the context.
        #
        # === Examples
        #
        #   sock = OpenSSL::SSL::SSLSocket.open('localhost', 443)
        #   sock.connect # Initiates a connection to localhost:443
        #
        # with SSLContext:
        #
        #   ctx = OpenSSL::SSL::SSLContext.new
        #   sock = OpenSSL::SSL::SSLSocket.open('localhost', 443, context: ctx)
        #   sock.connect # Initiates a connection to localhost:443 with SSLContext
        def open(remote_host, remote_port, local_host=nil, local_port=nil, context: nil)
          sock = ::TCPSocket.open(remote_host, remote_port, local_host, local_port)
          if context.nil?
            return OpenSSL::SSL::SSLSocket.new(sock)
          else
            return OpenSSL::SSL::SSLSocket.new(sock, context)
          end
        end
      end
    end

    if defined?(DTLSSocket)
    class DTLSSocket
      def initialize(io, context = SSLContext.dtls, **kwargs)
        super
      end

      # Works as SSLSocket#blocking, but also wakes up when #event_timeout
      # expires, and calls #handle_events before retrying.
      #
      # _timeout_ applies to the whole operation and is not extended by a
      # retransmission. A wait can end without progress, when the timer
      # expires or a datagram that DTLS discards arrives, so the deadline is
      # checked after each wait.
      private def blocking(timeout = self.timeout)
        if timeout
          deadline = Process.clock_gettime(Process::CLOCK_MONOTONIC) + timeout
        end

        while true
          ret = yield
          if :wait_readable != ret && :wait_writable != ret
            return ret
          end

          wait = event_timeout
          if deadline
            now = Process.clock_gettime(Process::CLOCK_MONOTONIC)
            remaining = [0, deadline - now].max
            wait = remaining if !wait || remaining < wait
          end
          if :wait_readable == ret
            io.wait_readable(wait)
          else
            io.wait_writable(wait)
          end

          if deadline
            now = Process.clock_gettime(Process::CLOCK_MONOTONIC)
            now < deadline or raise IO_TimeoutError,
              "Timed out while waiting to become " \
              "#{:wait_readable == ret ? "readable" : "writable"}!"
          end
          handle_events
        end
      end
    end
    end

    ##
    # SSLServer represents a TCP/IP server socket with Secure Sockets Layer.
    #
    # *Deprecated.* Use TCPServer or Socket to accept a TCP connection, and
    # then wrap it with OpenSSL::SSL::SSLSocket.
    # See also OpenSSL::SSL::SSLSocket#accept.
    class SSLServer
      include SocketForwarder

      # When set to +true+, #accept will immediately perform the SSL/TLS
      # handshake after accepting a TCP connection. Defaults to +true+.
      #
      # *NOTE*: #accept performs the SSL/TLS handshake synchronously. A slow
      # client can therefore prevent the server from accepting new connections
      # indefinitely. For this reason, SSLServer is deprecated.
      attr_accessor :start_immediately

      # Creates a new instance of SSLServer.
      # * _srv_ is an instance of TCPServer.
      # * _ctx_ is an instance of OpenSSL::SSL::SSLContext.
      def initialize(svr, ctx)
        @svr = svr
        @ctx = ctx
        if !ctx.frozen? && !ctx.session_id_context
          # see #6137 - session id may not exceed 32 bytes
          prng = ::Random.new($0.hash)
          session_id = prng.bytes(16).unpack1('H*')
          @ctx.session_id_context = session_id
        end
        @start_immediately = true
      end

      # Returns the TCPServer passed to the SSLServer when initialized.
      def to_io
        @svr
      end

      # See TCPServer#listen for details.
      def listen(backlog=Socket::SOMAXCONN)
        @svr.listen(backlog)
      end

      # See BasicSocket#shutdown for details.
      def shutdown(how=Socket::SHUT_RDWR)
        @svr.shutdown(how)
      end

      # Works similar to TCPServer#accept.
      #
      # *NOTE*: SSLServer is deprecated. See #start_immediately for details.
      def accept
        # Socket#accept returns [socket, addrinfo].
        # TCPServer#accept returns a socket.
        # The following comma strips addrinfo.
        sock, = @svr.accept
        begin
          ssl = OpenSSL::SSL::SSLSocket.new(sock, @ctx)
          ssl.sync_close = true
          ssl.accept if @start_immediately
          ssl
        rescue Exception => ex
          if ssl
            ssl.close
          else
            sock.close
          end
          raise ex
        end
      end

      # See IO#close for details.
      def close
        @svr.close
      end
    end
  end
end

end
