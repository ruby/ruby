# frozen_string_literal: false
if $mingw or $mswin
  $libs = append_library($libs, "ws2_32")
  create_makefile("-test-/win32/socket_mode")
end
