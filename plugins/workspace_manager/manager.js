(function () {
  const h = React.createElement;
  const api = OverlayManagerApi.create();
  const {AppView} = OverlayManagerViews;
  const {useManagerController} = OverlayManagerController;

  function App() {
    return h(AppView, {controller: useManagerController(api)});
  }
  ReactDOM.createRoot(document.getElementById('root')).render(h(App));
}());
