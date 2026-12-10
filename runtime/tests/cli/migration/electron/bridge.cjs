const { contextBridge, ipcRenderer } = require('electron');
contextBridge.exposeInMainWorld('notes', { save: () => ipcRenderer.invoke('save-note') });
