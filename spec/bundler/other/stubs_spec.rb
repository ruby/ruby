# frozen_string_literal: true

Bundler::TestCase.describe Spec::Stubs do
  let(:object) do
    Class.new do
      def self.greet(name, mark: ".") = "hello #{name}#{mark}"
      def self.secret = "secret"
      private_class_method :secret
    end
  end

  it "replaces a method with a value or a block and records the calls" do
    calls = stub!(object, :greet, "hi")
    expect(object.greet("a", mark: "!")).to eq("hi")
    expect(object.greet("b")).to eq("hi")
    expect(calls).to eq([["a", { mark: "!" }], ["b"]])

    stub!(object, :greet) {|name, mark: "?", &block| block.call("#{name}#{mark}") }
    expect(object.greet("c", &:upcase)).to eq("C?")
    expect(calls.size).to eq(2)
  end

  it "keeps the visibility of the method" do
    stub!(object, :secret, "public?")
    expect(object.send(:secret)).to eq("public?")
    expect { object.secret }.to raise_error(NoMethodError, /private method/)
  end

  it "restores methods and constants, also after they were replaced twice" do
    originals = [RUBY_ENGINE, File::ALT_SEPARATOR, object.greet("a"), object.inspect]

    stub_const("RUBY_ENGINE", "first")
    stub_const("RUBY_ENGINE", "second")
    stub_const("File::ALT_SEPARATOR", "|")
    2.times {|i| stub!(object, :greet, i) }
    stub!(object, :inspect, "inherited")
    expect([RUBY_ENGINE, File::ALT_SEPARATOR, object.greet("a"), object.inspect]).to eq(["second", "|", 1, "inherited"])

    described_class.restore

    expect(described_class).not_to be_any
    expect([RUBY_ENGINE, File::ALT_SEPARATOR, object.greet("a"), object.inspect]).to eq(originals)
  end

  it "rejects a method or a constant that does not exist" do
    expect { stub!(object, :missing) }.to raise_error(NameError, /missing/)
    expect { stub_const("File::MISSING", 1) }.to raise_error(NameError, /MISSING/)
    expect(described_class).not_to be_any
  end
end
