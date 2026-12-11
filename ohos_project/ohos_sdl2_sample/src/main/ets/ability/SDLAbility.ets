import { AbilityConstant, Configuration, UIAbility, Want } from "@kit.AbilityKit";
import { window } from "@kit.ArkUI";
import native from "libSDL2.so";
import { getArkTSFactories } from "../common/SDLArkTSFactories";

export default class SDLAbility extends UIAbility {
  onCreate(want: Want, launchParam: AbilityConstant.LaunchParam): void {
    native.handleAbilityOnCreate(this, want, launchParam, this.context.resourceManager, getArkTSFactories());
  }
  onWindowStageCreate(windowStage: window.WindowStage): void {
    native.handleAbilityOnWindowStageCreate(windowStage);
  }
  onWindowStageWillDestroy(windowStage: window.WindowStage): void {
    native.handleAbilityOnWindowStageWillDestroy(windowStage);
  }
  onWindowStageDestroy(): void {
    native.handleAbilityOnWindowStageDestroy();
  }
  onWindowStageRestore(windowStage: window.WindowStage): void {
    native.handleAbilityOnWindowStageRestore(windowStage);
  }
  onDestroy(): void | Promise<void> {
    native.handleAbilityOnDestroy();
  }
  onWillForeground(): void {
    native.handleAbilityOnWillForeground();
  }
  onForeground(): void {
    native.handleAbilityOnForeground();
  }
  onDidForeground(): void {
    native.handleAbilityOnDidForeground();
  }
  onWillBackground(): void {
    native.handleAbilityOnWillBackground();
  }
  onBackground(): void {
    native.handleAbilityOnBackground();
  }
  onDidBackground(): void {
    native.handleAbilityOnDidBackground();
  }
  onConfigurationUpdate(newConfig: Configuration): void {
    native.handleAbilityOnConfigurationUpdate(newConfig);
  }
  onMemoryLevel(level: AbilityConstant.MemoryLevel): void {
    native.handleAbilityOnMemoryLevel(level);
  }
}
