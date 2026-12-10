const { BrowserWindow, ipcMain } = require('electron');
new BrowserWindow({width: 810, height: 640, title: 'Notes', webPreferences: {preload: 'bridge.cjs'}});
ipcMain.handle('save-note', () => 1);
