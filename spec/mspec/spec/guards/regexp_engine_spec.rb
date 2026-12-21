require 'spec_helper'
require 'mspec/guards'

RSpec.describe RegexpEngineGuard, ".engine?" do
  it "returns true if the engine is one of the given names" do
    allow(RegexpEngineGuard).to receive(:engine).and_return("naraku")
    expect(RegexpEngineGuard.engine?(:onigmo, :naraku)).to eq(true)
    expect(RegexpEngineGuard.engine?("naraku")).to eq(true)
  end

  it "returns false if the engine is none of the given names" do
    allow(RegexpEngineGuard).to receive(:engine).and_return("onigmo")
    expect(RegexpEngineGuard.engine?(:naraku)).to eq(false)
  end

  it "returns false for any name if the implementation does not tell the engine" do
    allow(RegexpEngineGuard).to receive(:engine).and_return(nil)
    expect(RegexpEngineGuard.engine?(:onigmo, :naraku)).to eq(false)
  end
end

RSpec.describe RegexpEngineGuard, ".engine" do
  it "returns Ruby::REGEXP_ENGINE if it is defined" do
    if defined?(Ruby::REGEXP_ENGINE)
      expect(RegexpEngineGuard.engine).to eq(Ruby::REGEXP_ENGINE)
    else
      expect(RegexpEngineGuard.engine).to eq(nil)
    end
  end
end

RSpec.describe Object, "#regexp_engine_is" do
  before :each do
    @guard = RegexpEngineGuard.new :dummy
    allow(RegexpEngineGuard).to receive(:new).and_return(@guard)
    ScratchPad.clear
  end

  it "yields when .engine? returns true" do
    allow(RegexpEngineGuard).to receive(:engine?).and_return(true)
    regexp_engine_is(:naraku) { ScratchPad.record :yield }
    expect(ScratchPad.recorded).to eq(:yield)
  end

  it "does not yield when .engine? returns false" do
    allow(RegexpEngineGuard).to receive(:engine?).and_return(false)
    regexp_engine_is(:naraku) { ScratchPad.record :yield }
    expect(ScratchPad.recorded).not_to eq(:yield)
  end

  it "does not yield when the implementation does not tell the engine" do
    allow(RegexpEngineGuard).to receive(:engine).and_return(nil)
    regexp_engine_is(:onigmo, :naraku) { ScratchPad.record :yield }
    expect(ScratchPad.recorded).not_to eq(:yield)
  end

  it "sets the name of the guard to :regexp_engine_is" do
    regexp_engine_is(:naraku) { }
    expect(@guard.name).to eq(:regexp_engine_is)
  end

  it "calls #unregister even when an exception is raised in the guard block" do
    allow(RegexpEngineGuard).to receive(:engine?).and_return(true)
    expect(@guard).to receive(:unregister)
    expect do
      regexp_engine_is(:naraku) { raise Exception }
    end.to raise_error(Exception)
  end
end

RSpec.describe Object, "#regexp_engine_is_not" do
  before :each do
    @guard = RegexpEngineGuard.new :dummy
    allow(RegexpEngineGuard).to receive(:new).and_return(@guard)
    ScratchPad.clear
  end

  it "does not yield when .engine? returns true" do
    allow(RegexpEngineGuard).to receive(:engine?).and_return(true)
    regexp_engine_is_not(:naraku) { ScratchPad.record :yield }
    expect(ScratchPad.recorded).not_to eq(:yield)
  end

  it "yields when .engine? returns false" do
    allow(RegexpEngineGuard).to receive(:engine?).and_return(false)
    regexp_engine_is_not(:naraku) { ScratchPad.record :yield }
    expect(ScratchPad.recorded).to eq(:yield)
  end

  it "yields when the implementation does not tell the engine" do
    allow(RegexpEngineGuard).to receive(:engine).and_return(nil)
    regexp_engine_is_not(:naraku) { ScratchPad.record :yield }
    expect(ScratchPad.recorded).to eq(:yield)
  end

  it "sets the name of the guard to :regexp_engine_is_not" do
    regexp_engine_is_not(:naraku) { }
    expect(@guard.name).to eq(:regexp_engine_is_not)
  end
end
