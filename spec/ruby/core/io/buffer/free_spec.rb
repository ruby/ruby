require_relative '../../../spec_helper'

describe "IO::Buffer#free" do
  context "with a buffer created with .new" do
    it "frees internal memory and nullifies the buffer" do
      buffer = IO::Buffer.new(4)
      buffer.free
      buffer.null?.should == true
    end

    it "frees mapped memory and nullifies the buffer" do
      buffer = IO::Buffer.new(4, IO::Buffer::MAPPED)
      buffer.free
      buffer.null?.should == true
    end
  end

  context "with a file-backed buffer created with .map" do
    it "frees mapped memory and nullifies the buffer" do
      File.open(__FILE__, "r") do |file|
        buffer = IO::Buffer.map(file, nil, 0, IO::Buffer::READONLY)
        buffer.free
        buffer.null?.should == true
      end
    end
  end

  context "with a String-backed buffer created with .for" do
    context "without a block" do
      it "disassociates the buffer from the string and nullifies the buffer" do
        string = +"test"
        buffer = IO::Buffer.for(string)
        # Read-only buffer, can't modify the string.
        buffer.free
        buffer.null?.should == true
      end
    end

    context "with a block" do
      ruby_version_is ""..."4.1" do
        it "disassociates the buffer from the string and nullifies the buffer" do
          string = +"test"
          IO::Buffer.for(string) do |buffer|
            buffer.set_string("meat")
            buffer.free
            buffer.null?.should == true
          end
          string.should == "meat"
        end
      end

      ruby_version_is "4.1" do
        it "is disallowed for a mutable String, raising IO::Buffer::LockedError" do
          IO::Buffer.for(+"test") do |buffer|
            -> { buffer.free }.should.raise(IO::Buffer::LockedError, "Buffer is locked!")
            buffer.get_string.should == "test"
          end
        end

        it "nullifies the buffer for a frozen String" do
          IO::Buffer.for("test".freeze) do |buffer|
            buffer.free
            buffer.null?.should == true
          end
        end
      end
    end
  end

  context "with a String-backed buffer created with .string" do
    ruby_version_is ""..."4.1" do
      it "disassociates the buffer from the string and nullifies the buffer" do
        string =
          IO::Buffer.string(4) do |buffer|
            buffer.set_string("meat")
            buffer.free
            buffer.null?.should == true
          end
        string.should == "meat"
      end
    end

    ruby_version_is "4.1" do
      it "is disallowed, raising IO::Buffer::LockedError" do
        IO::Buffer.string(4) do |buffer|
          -> { buffer.free }.should.raise(IO::Buffer::LockedError, "Buffer is locked!")
        end
      end
    end
  end

  it "can be called repeatedly without an error" do
    buffer = IO::Buffer.new(4)
    buffer.free
    buffer.null?.should == true
    buffer.free
    buffer.null?.should == true
  end

  ruby_version_is "3.4" do
    it "resets the buffer to a valid empty state" do
      buffer = IO::Buffer.new(4)
      buffer.free

      buffer.null?.should == true
      buffer.empty?.should == true
      buffer.valid?.should == true
      buffer.get_string.should == ""
    end
  end

  ruby_version_is "4.1" do
    it "raises FrozenError without freeing a frozen buffer" do
      buffer = IO::Buffer.new(4)
      buffer.set_string("test")
      buffer.freeze

      -> { buffer.free }.should.raise(FrozenError)
      buffer.null?.should == false
      buffer.get_string.should == "test"
    end

    it "allows internal cleanup after a buffer is frozen inside .for" do
      string = +"test"
      buffer = IO::Buffer.for(string, &:freeze)

      buffer.null?.should == true
      (string << "!").should == "test!"
    end
  end

  it "is disallowed while locked, raising IO::Buffer::LockedError" do
    buffer = IO::Buffer.new(4)
    buffer.locked do
      -> { buffer.free }.should.raise(IO::Buffer::LockedError, "Buffer is locked!")
    end
    buffer.free
    buffer.null?.should == true
  end

  context "with a slice of a buffer" do
    ruby_version_is ""..."4.1" do
      it "nullifies the slice, not touching the buffer" do
        buffer = IO::Buffer.new(4)
        slice = buffer.slice(0, 2)

        slice.free
        slice.null?.should == true
        buffer.null?.should == false

        buffer.free
      end
    end

    it "nullifies buffer, invalidating the slice" do
      buffer = IO::Buffer.new(4)
      slice = buffer.slice(0, 2)

      buffer.free
      slice.valid?.should == false

      ruby_version_is ""..."4.1" do
        slice.null?.should == false
      end

      ruby_version_is "4.1" do
        # Offset-based slices resolve their base from the freed source.
        slice.null?.should == true
      end
    end
  end
end
