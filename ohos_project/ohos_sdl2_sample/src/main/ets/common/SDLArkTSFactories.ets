/* Factories the native side cannot create on its own: the native code has no access to
   the ArkTS global scope, so such objects are built here and handed over once. */

import { common } from '@kit.AbilityKit';
import { BusinessError } from '@kit.BasicServicesKit';
import { fileUri, picker } from '@kit.CoreFileKit';

function makeNewLocalStorage(initializingProperties?: object): LocalStorage {
  return new LocalStorage(initializingProperties);
}

export function getLocalStorageFactories(): Record<string, object> {
  return {
    'makeNewLocalStorage': makeNewLocalStorage
  };
}

/**
 * Creates the shared directory Download/<bundle name> through the download mode
 * of the file picker.
 *
 * The download mode skips the picker UI, and the directory it creates already
 * carries persistent access rights for this application.
 *
 * @param context The UIAbilityContext the picker is created from.
 * @returns The absolute path of the directory, or an empty string when the
 *          directory could not be created. The function never rejects, so the
 *          caller only has to check for the empty string.
 */
async function requestDownloadDir(context: common.UIAbilityContext): Promise<string> {
  const options = new picker.DocumentSaveOptions();
  options.pickerMode = picker.DocumentPickerMode.DOWNLOAD;

  try {
    const documentViewPicker = new picker.DocumentViewPicker(context);
    const uris: Array<string> = await documentViewPicker.save(options);

    if (uris === undefined || uris.length === 0) {
      return '';
    }

    /* The picker answers with a file inside that directory, not with the
       directory itself. */
    const filePath = new fileUri.FileUri(uris[0]).path;
    const lastSlash = filePath.lastIndexOf('/');

    return lastSlash > 0 ? filePath.substring(0, lastSlash) : '';
  } catch (error) {
    const err = error as BusinessError;
    console.error(`requestDownloadDir failed, code: ${err.code}, message: ${err.message}`);
    return '';
  }
}

export function getFileFactories(): Record<string, object> {
  return {
    'requestDownloadDir': requestDownloadDir
  };
}

export function getArkTSFactories(): Record<string, object> {
  const factories: Record<string, object> = {};

  /* The native side receives the factories themselves, not their results: it
     calls the one it needs and takes the functions out of the returned record. */
  factories['LocalStorage'] = getLocalStorageFactories;
  factories['File'] = getFileFactories;
  return factories;
}
