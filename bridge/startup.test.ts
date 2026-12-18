import { expect, test } from "bun:test";
import { buddyCommand } from "./cli";
import { checkOptions } from "./startup";

test("startup commands are discoverable without starting a bridge", () => {
  expect(buddyCommand().commands.map((cmd) => cmd.name())).toEqual([
    "install",
    "status",
    "uninstall",
  ]);
});

test("only valid device IPs and project IDs enter the scheduled command", () => {
  checkOptions({});
  checkOptions({ wifi: "192.0.2.12", project: "my-project_1" });
  for (const wifi of ["", "localhost", "192.0.2.1 --bridge", "300.1.2.3"]) {
    expect(() => checkOptions({ wifi })).toThrow();
  }
  for (const project of ["", "--bridge", "a b", 'a"b', "a\nb"]) {
    expect(() => checkOptions({ project })).toThrow();
  }
});
