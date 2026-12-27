import { mount } from 'svelte';
import App from './App.svelte';
import { applyTheme, readTheme } from './lib/theme';
import './palettes.css';
import './app.css';

const target = document.getElementById('app');
if (!target) throw new Error('no #app element');
applyTheme(readTheme());
mount(App, { target });
