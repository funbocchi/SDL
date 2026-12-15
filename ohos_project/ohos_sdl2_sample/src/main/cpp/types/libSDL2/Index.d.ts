import { AbilityConstant, Configuration, UIAbility, Want } from '@kit.AbilityKit';
import { NodeContent, window } from '@kit.ArkUI';
import { resourceManager } from '@kit.LocalizationKit';

/**
 * Ability lifecycle, forwarded to the native side, which creates and drives the SDL
 * window for it. The names follow the UIAbility callbacks one to one.
 *
 * `resMgr` gives the native layer access to the resources packed inside the HAP.
 * `appLibrary` is optional and defaults to "libmain.so".
 *
 * Returns 0 when the native side finished initialising, a negative number otherwise.
 */
export const handleAbilityOnCreate: (ability: UIAbility, want: Want,
  launchParam: AbilityConstant.LaunchParam, resMgr: resourceManager.ResourceManager,
  arkTSFactories: Record<string, object>, appLibrary?: string) => number;

export const handleAbilityOnWindowStageCreate: (windowStage: window.WindowStage) => void;

export const handleAbilityOnWindowStageWillDestroy: (windowStage: window.WindowStage) => void;

export const handleAbilityOnWindowStageRestore: (windowStage: window.WindowStage) => void;

export const handleAbilityOnWindowStageDestroy: () => void;

export const handleAbilityOnWillForeground: () => void;

export const handleAbilityOnForeground: () => void;

export const handleAbilityOnDidForeground: () => void;

export const handleAbilityOnWillBackground: () => void;

export const handleAbilityOnBackground: () => void;

export const handleAbilityOnDidBackground: () => void;

export const handleAbilityOnPrepareToTerminate: () => boolean;

export const handleAbilityOnPrepareToTerminateAsync: () => Promise<boolean>;

export const handleAbilityOnConfigurationUpdate: (newConfig: Configuration) => void;

export const handleAbilityOnMemoryLevel: (level: AbilityConstant.MemoryLevel) => void;

export const handleAbilityOnDestroy: () => void;

/**
 * Creates the XComponent of the given SDL window, binds a SurfaceHolder to it and adds
 * the node to the NodeContent the page provides. Called from the page aboutToAppear.
 */
export const handleNodeContentRegister: (nodeContent: NodeContent, sdlWindowId: number) => boolean;
